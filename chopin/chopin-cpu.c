// SPDX-License-Identifier: GPL-2.0-only
/* MT6891Z/CZA. Confirm the boot rails before allowing a clock change. */
#include <linux/bitfield.h>
#include <linux/capability.h>
#include <linux/cpufreq.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/mt6359p/registers.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/mt6315-regulator.h>

#define PLL_PCW GENMASK(21, 0)
#define PLL_POS GENMASK(26, 24)
#define CLK_DIV GENMASK(21, 17)
#define CLK_SRC GENMASK(10, 9)
#define PMIF_STATE GENMASK(3, 1)

struct cluster_clock {
	const char *name;
	u16 pll;
	u16 div;
};

static const struct cluster_clock cluster[] = {
	{ "a55", 0x20c, 0x2a0 },
	{ "bl0", 0x21c, 0x2a4 },
	{ "bl1", 0x22c, 0x2a8 },
	{ "bl2", 0x23c, 0x2ac },
	{ "bl3", 0x24c, 0x2b0 },
	{ "cci", 0x25c, 0x2e0 },
};

struct cpu_view {
	struct mutex lock;
	struct mutex register_lock;
	void __iomem *pll, *mux, *top, *infra, *pmif;
	u32 initial[ARRAY_SIZE(cluster)];
	unsigned int reads;
	bool fault;
	bool registered, stopping;
	u32 transitions, errors;
	struct regmap *pmic;
	struct cpufreq_driver driver;
};

static u32 rate_khz(u32 con1, u32 sel)
{
	u32 post = FIELD_GET(PLL_POS, con1);
	u32 div = FIELD_GET(CLK_DIV, sel);
	u32 khz;

	if (post > 4 || FIELD_GET(CLK_SRC, sel) != 1)
		return 0;
	khz = (FIELD_GET(PLL_PCW, con1) * 26000ULL) >> (14 + post);
	if (!div || div == 8 || div == 16 || div == 24)
		return khz;
	if (div > 8 && div < 12)
		return khz * (12 - div) / 4;
	if (div > 16 && div < 21)
		return khz * (21 - div) / 5;
	if (div > 24 && div < 30)
		return khz * (30 - div) / 6;
	return 0;
}

static ssize_t clocks_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cpu_view *v = dev_get_drvdata(dev);
	int i, n = 0;

	for (i = 0; i < ARRAY_SIZE(cluster); ++i) {
		u32 c = readl(v->pll + cluster[i].pll);
		u32 m = readl(v->mux + cluster[i].div);

		n += sysfs_emit_at(buf, n,
			"%s initial_khz=%u khz=%u src=%lu div=%lu post=%lu on=%u pcw=%lu\n",
			cluster[i].name, v->initial[i], rate_khz(c, m),
			FIELD_GET(CLK_SRC, m), FIELD_GET(CLK_DIV, m), FIELD_GET(PLL_POS, c),
			readl(v->pll + cluster[i].pll - 4) & 1, FIELD_GET(PLL_PCW, c));
	}
	n += sysfs_emit_at(buf, n, "disp_sel=%u pmic_gates=%u spmi_sel=%u\n",
			   readl(v->top + 0x20) & 0x8f, readl(v->infra + 0x90) & 3,
			   readl(v->top + 0x110) & 0x87);
	return n;
}
static DEVICE_ATTR_RO(clocks);

/* The shipping mt6885-pmif and the ACK mt6873 table both use software
 * channel 2, interface 6. Only issue single-byte extended read requests.
 * Never program WDATA, set the write bit or reset the bus.
 */
static int read_buck(struct cpu_view *v, u8 sid, u16 reg, u8 *value)
{
	u32 st;
	int rc;

	if (v->fault || (sid != 6 && sid != 7))
		return -EIO;
	if (FIELD_GET(PMIF_STATE, readl(v->pmif + 0xca8)))
		return -EBUSY;
	writel(3U << 30 | (u32)sid << 24 | reg, v->pmif + 0xc80);
	rc = readl_poll_timeout(v->pmif + 0xca8, st, FIELD_GET(PMIF_STATE, st) == 6,
				 5, 10000);
	if (!rc) {
		*value = readl(v->pmif + 0xc94) & 0xff;
		writel(1, v->pmif + 0xca4);
		rc = readl_poll_timeout(v->pmif + 0xca8, st, !FIELD_GET(PMIF_STATE, st),
					 5, 10000);
	}
	if (rc)
		v->fault = true;
	else
		v->reads++;
	return rc;
}

static int report_buck(struct cpu_view *v, char *buf, int n, const char *name,
		       u8 sid, u16 target, u16 monitor)
{
	u8 sel, actual, enabled;
	int ret;

	ret = read_buck(v, sid, target, &sel);
	if (!ret)
		ret = read_buck(v, sid, monitor, &actual);
	if (!ret)
		ret = read_buck(v, sid, monitor + 4, &enabled);
	if (ret)
		return n + sysfs_emit_at(buf, n, "%s err=%d\n", name, ret);
	return n + sysfs_emit_at(buf, n, "%s selector=%u monitor=%u enabled=%u\n",
				 name, sel, actual, enabled & 1);
}

struct sram_state {
	u32 hw, sel1, val1, sel2, val2;
};

static int read_sram(struct cpu_view *v, struct sram_state *s)
{
	struct regmap *p = v->pmic;

	if (regmap_read(p, MT6359P_HWCID, &s->hw) ||
	    s->hw < MT6359P_CHIP_VER || s->hw >> 8 != 0x59)
		return -ENODEV;
	if (regmap_read(p, MT6359P_LDO_VSRAM_PROC1_ELR, &s->sel1) ||
	    regmap_read(p, MT6359P_LDO_VSRAM_PROC1_VOSEL1, &s->val1) ||
	    regmap_read(p, MT6359P_LDO_VSRAM_PROC2_ELR, &s->sel2) ||
	    regmap_read(p, MT6359P_LDO_VSRAM_PROC2_VOSEL1, &s->val2))
		return -EIO;
	s->sel1 &= 0x7f;
	s->val1 = s->val1 >> 8 & 0x7f;
	s->sel2 &= 0x7f;
	s->val2 = s->val2 >> 8 & 0x7f;
	return 0;
}

static ssize_t supplies_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cpu_view *v = dev_get_drvdata(dev);
	struct sram_state s = {};
	u32 gate, top, init, inf, arb, enabled;
	int n = 0;

	guard(mutex)(&v->lock);
	if (!read_sram(v, &s)) {
		n += sysfs_emit_at(buf, n, "sram1 selector=%u monitor=%u\n", s.sel1, s.val1);
		n += sysfs_emit_at(buf, n, "sram2 selector=%u monitor=%u\n", s.sel2, s.val2);
	} else {
		n += sysfs_emit_at(buf, n, "sram unavailable\n");
	}
	n += sysfs_emit_at(buf, n, "pmic=%04x\n", s.hw);
	gate = readl(v->infra + 0x90) & 3;
	top = readl(v->top + 0x110) & 0x87;
	if (gate || (top & BIT(7)))
		return n + sysfs_emit_at(buf, n, "pmif gated=%u master=%u\n", gate, top);
	init = readl(v->pmif) & 1;
	inf = readl(v->pmif + 0x24) & BIT(6);
	arb = readl(v->pmif + 0x150) & BIT(6);
	enabled = readl(v->pmif + 0x3b4) & 1;
	n += sysfs_emit_at(buf, n, "init=%u interface=%u arbiter=%u enabled=%u\n",
			   init, !!inf, !!arb, enabled);
	if (!init || !inf || !arb || !enabled || v->fault)
		return n;
	n = report_buck(v, buf, n, "6_vbuck1", 6, MT6315_BUCK_TOP_ELR0, MT6315_VBUCK1_DBG0);
	n = report_buck(v, buf, n, "7_vbuck1", 7, MT6315_BUCK_TOP_ELR0, MT6315_VBUCK1_DBG0);
	n = report_buck(v, buf, n, "7_vbuck3", 7, MT6315_BUCK_TOP_ELR4, MT6315_VBUCK3_DBG0);
	return n + sysfs_emit_at(buf, n, "reads=%u fault=%u\n", v->reads, v->fault);
}
static struct device_attribute dev_attr_supplies = __ATTR(supplies, 0400, supplies_show, NULL);

/* One clock domain for the four A78s, as in MT6891 mainline MCUCFG.
 * The shipping per-unit B tables already allow 1162/1258 MHz at 612.5/
 * 625 mV. Keep the A55 and CCI clocks fixed and do not change either rail.
 * This experiment is off until explicitly started on the characterized unit.
 */
static struct cpufreq_frequency_table little_table[] = {
	{ .frequency = 1791000 }, { .frequency = CPUFREQ_TABLE_END },
};

static struct cpufreq_frequency_table big_table[] = {
	{ .frequency = 730000 }, { .frequency = 902000 },
	{ .frequency = 1046000 }, { .frequency = 1162000 },
	{ .frequency = CPUFREQ_TABLE_END },
};

static int check_rails(struct cpu_view *v)
{
	struct sram_state s;
	u8 sel, val, enabled;

	if (v->fault || (readl(v->infra + 0x90) & 3) || (readl(v->top + 0x110) & BIT(7)) ||
	    !(readl(v->pmif) & 1) || !(readl(v->pmif + 0x24) & BIT(6)) ||
	    !(readl(v->pmif + 0x150) & BIT(6)) || !(readl(v->pmif + 0x3b4) & 1))
		return -EIO;
	/* LK leaves SRAM1 at 750 mV and SRAM2 at 1000 mV. The latter is
	 * shared by the A55 and CCI, which this driver does not change.
	 */
	if (read_sram(v, &s) || s.sel1 != s.val1 || s.val1 != 40 ||
	    s.sel2 != s.val2 || s.val2 != 80)
		return -ERANGE;
	if (read_buck(v, MT6315_PP, MT6315_BUCK_TOP_ELR0, &sel) ||
	    read_buck(v, MT6315_PP, MT6315_VBUCK1_DBG0, &val) ||
	    read_buck(v, MT6315_PP, MT6315_VBUCK1_DBG4, &enabled))
		return -EIO;
	return sel == 104 && val == sel && (enabled & 1) ? 0 : -ERANGE;
}

static u32 domain_rate(struct cpu_view *v, int id)
{
	u32 pll = readl(v->pll + cluster[id].pll);
	u32 mux = readl(v->mux + cluster[id].div);

	if (!(readl(v->pll + cluster[id].pll - 4) & 1) || FIELD_GET(CLK_DIV, mux) != 8)
		return 0;
	return DIV_ROUND_CLOSEST(rate_khz(pll, mux), 1000) * 1000;
}

/* Follow the MCUCFG mux and ARMPLL PCW update order. Keep unrelated
 * CON1 and divider bits intact. Never retune a PLL still in use.
 */
static bool big_parent(struct cpu_view *v, u32 source)
{
	int i;
	bool ok = true;

	for (i = 1; i <= 4; i++) {
		void __iomem *mux = v->mux + cluster[i].div;
		u32 val = readl(mux);

		writel((val & ~CLK_SRC) | FIELD_PREP(CLK_SRC, source), mux);
		if (FIELD_GET(CLK_SRC, readl(mux)) != source)
			ok = false;
	}
	return ok;
}

static bool big_program(struct cpu_view *v, const u32 *words)
{
	int i;

	for (i = 1; i <= 4; i++) {
		void __iomem *pll = v->pll + cluster[i].pll;

		writel(words[i] & ~BIT(31), pll);
		writel(words[i] | BIT(31), pll);
	}
	udelay(20);
	for (i = 1; i <= 4; i++)
		if ((words[i] ^ readl(v->pll + cluster[i].pll)) & (PLL_PCW | PLL_POS))
			return false;
	return true;
}

static int retune_big(struct cpu_view *v, unsigned int khz)
{
	u32 before[5], after[5], post = khz == 730000 ? 2 : 1;
	u32 pcw = div_u64((u64)khz << (14 + post), 26000);
	u32 old = domain_rate(v, 1);
	int i;
	bool ok;

	if (khz != 730000 && khz != 902000 && khz != 1046000 && khz != 1162000)
		return -EINVAL;
	for (i = 1; i <= 4; i++) {
		if (!old || domain_rate(v, i) != old)
			return -EIO;
		before[i] = readl(v->pll + cluster[i].pll);
		after[i] = (before[i] & ~(PLL_PCW | PLL_POS | BIT(31))) |
			   FIELD_PREP(PLL_POS, post) | FIELD_PREP(PLL_PCW, pcw);
	}
	if (khz == old)
		return 0;
	if (khz > old && check_rails(v))
		return -ERANGE;
	/* 26 MHz is independent of all CPU supply and PLL settings. */
	preempt_disable();
	ok = big_parent(v, 0);
	if (ok && !big_program(v, after)) {
		big_program(v, before);
		ok = false;
	}
	if (!big_parent(v, 1))
		ok = false;
	preempt_enable();
	for (i = 1; i <= 4; i++)
		if (domain_rate(v, i) != khz)
			ok = false;
	if (!ok) {
		v->errors++;
		return -EIO;
	}
	v->transitions++;
	return 0;
}

static unsigned int policy_get(unsigned int cpu)
{
	struct cpu_view *v = cpufreq_get_driver_data();

	guard(mutex)(&v->lock);
	return domain_rate(v, cpu < 4 ? 0 : 1);
}

static int policy_init(struct cpufreq_policy *p)
{
	int base = p->cpu < 4 ? 0 : 4, i;

	if (p->cpu >= 8)
		return -EINVAL;
	for (i = base; i < base + 4; i++)
		cpumask_set_cpu(i, p->cpus);
	p->driver_data = cpufreq_get_driver_data();
	p->freq_table = base ? big_table : little_table;
	p->cpuinfo.transition_latency = 500000;
	p->transition_delay_us = 2500;
	return 0;
}

static int policy_target(struct cpufreq_policy *p, unsigned int index)
{
	struct cpu_view *v = p->driver_data;
	u32 rate = p->freq_table[index].frequency;

	if (p->cpu < 4)
		return rate == 1791000 ? 0 : -EINVAL;
	guard(mutex)(&v->lock);
	if ((v->stopping || v->errors || v->fault) && rate > 730000)
		return -EIO;
	return retune_big(v, rate);
}

static int initial_check(struct cpu_view *v)
{
	u8 sel, val, enabled;
	int i;

	guard(mutex)(&v->lock);
	if (num_possible_cpus() != 8 || domain_rate(v, 0) != 1791000 ||
	    domain_rate(v, 5) != 800000 || v->stopping || v->errors)
		return -ENODEV;
	for (i = 1; i <= 4; i++)
		if (domain_rate(v, i) != 730000)
			return -ENODEV;
	if (check_rails(v))
		return -ERANGE;
	if (read_buck(v, MT6315_SP, MT6315_BUCK_TOP_ELR4, &sel) ||
	    read_buck(v, MT6315_SP, MT6315_VBUCK3_DBG0, &val) ||
	    read_buck(v, MT6315_SP, MT6315_VBUCK3_DBG4, &enabled))
		return -EIO;
	return sel == 160 && val == sel && (enabled & 1) ? 0 : -ERANGE;
}

static ssize_t policy_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cpu_view *v = dev_get_drvdata(dev);

	guard(mutex)(&v->lock);
	return sysfs_emit(buf, "registered=%u changes=%u errors=%u fault=%u\n",
			  READ_ONCE(v->registered), v->transitions, v->errors, v->fault);
}

static ssize_t policy_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	struct cpu_view *v = dev_get_drvdata(dev);
	int ret;

	if (!capable(CAP_SYS_ADMIN) || !sysfs_streq(buf, "start"))
		return -EPERM;
	guard(mutex)(&v->register_lock);
	if (v->registered)
		return -EALREADY;
	ret = initial_check(v);
	if (ret)
		return ret;
	v->driver = (struct cpufreq_driver){
		.name = "chopin",
		.flags = CPUFREQ_HAVE_GOVERNOR_PER_POLICY | CPUFREQ_CONST_LOOPS,
		.driver_data = v,
		.init = policy_init,
		.get = policy_get,
		.verify = cpufreq_generic_frequency_table_verify,
		.target_index = policy_target,
	};
	ret = cpufreq_register_driver(&v->driver);
	if (ret)
		return ret;
	WRITE_ONCE(v->registered, true);
	return count;
}
static struct device_attribute dev_attr_policy = __ATTR(policy, 0600, policy_show, policy_store);

static void chopin_cpu_stop(struct platform_device *pdev)
{
	struct cpu_view *v = platform_get_drvdata(pdev);

	guard(mutex)(&v->register_lock);
	guard(mutex)(&v->lock);
	v->stopping = true;
	if (v->registered)
		retune_big(v, 730000);
}

static void chopin_cpu_remove(struct platform_device *pdev)
{
	struct cpu_view *v = platform_get_drvdata(pdev);

	chopin_cpu_stop(pdev);
	if (v->registered)
		cpufreq_unregister_driver(&v->driver);
}

static struct attribute *cpu_attrs[] = {
	&dev_attr_clocks.attr, &dev_attr_supplies.attr, &dev_attr_policy.attr, NULL
};

static const struct attribute_group cpu_group = { .attrs = cpu_attrs };

static void put_wrapper(void *data)
{
	put_device(data);
}

static int observe_cpu(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *node;
	struct platform_device *wrapper;
	struct cpu_view *v;
	struct resource *r;
	int i, ret;

	if (!of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-vm-session") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-fixed-scanout"))
		return -ENODEV;
	v = devm_kzalloc(dev, sizeof(*v), GFP_KERNEL);
	if (!v)
		return -ENOMEM;
	mutex_init(&v->lock);
	mutex_init(&v->register_lock);
	node = of_parse_phandle(dev->of_node, "xiaomi,wrapper", 0);
	if (!node)
		return -EINVAL;
	wrapper = of_find_device_by_node(node);
	of_node_put(node);
	if (!wrapper)
		return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(dev, put_wrapper, &wrapper->dev);
	if (ret)
		return ret;
	v->pmic = dev_get_regmap(&wrapper->dev, NULL);
	if (!v->pmic)
		return -EPROBE_DEFER;
	v->pmif = devm_platform_get_and_ioremap_resource(pdev, 0, &r);
	if (IS_ERR(v->pmif))
		return PTR_ERR(v->pmif);
	if (r->start != 0x10027000 || resource_size(r) != 0xe00)
		return -EINVAL;
	v->pll = devm_ioremap(dev, 0x1000c000, 0xe00);
	v->mux = devm_ioremap(dev, 0x0c53a000, 0x1000);
	v->infra = devm_ioremap(dev, 0x10001000, 0x1000);
	v->top = devm_ioremap(dev, 0x10000000, 0x1000);
	if (!v->pll || !v->mux || !v->infra || !v->top)
		return -ENOMEM;
	for (i = 0; i < ARRAY_SIZE(cluster); i++)
		v->initial[i] = rate_khz(readl(v->pll + cluster[i].pll),
					 readl(v->mux + cluster[i].div));
	platform_set_drvdata(pdev, v);
	return devm_device_add_group(dev, &cpu_group);
}

static const struct of_device_id cpu_ids[] = {
	{ .compatible = "xiaomi,chopin-cpu-observe" }, {}
};
MODULE_DEVICE_TABLE(of, cpu_ids);
static struct platform_driver cpu_driver = {
	.probe = observe_cpu,
	.remove = chopin_cpu_remove,
	.shutdown = chopin_cpu_stop,
	.driver = { .name = "chopin-cpu", .of_match_table = cpu_ids,
		    .suppress_bind_attrs = true },
};
module_platform_driver(cpu_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin boot-rail CPUFreq trial and clock observation");
