// SPDX-License-Identifier: GPL-2.0-only
/* MT6891Z/CZA clock and rail observation. No rate or voltage controls. */
#include <linux/bitfield.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/mt6359/registers.h>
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
	void __iomem *pll, *mux, *top, *infra, *pmif;
	u32 initial[ARRAY_SIZE(cluster)];
	unsigned int reads;
	bool fault;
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
 * Never program WDATA, set the write bit, change clocks or reset the bus.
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

static ssize_t supplies_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cpu_view *v = dev_get_drvdata(dev);
	struct device_node *node;
	struct platform_device *pdev;
	struct regmap *pmic;
	u32 gate, top, init, inf, arb, enabled;
	unsigned int raw[4];
	int n = 0;

	guard(mutex)(&v->lock);
	node = of_parse_phandle(dev->of_node, "xiaomi,wrapper", 0);
	pdev = of_find_device_by_node(node);
	of_node_put(node);
	if (!pdev)
		return -ENODEV;
	pmic = dev_get_regmap(&pdev->dev, NULL);
	if (pmic && !regmap_read(pmic, MT6359_LDO_VSRAM_PROC1_ELR, &raw[0]) &&
	    !regmap_read(pmic, MT6359_LDO_VSRAM_PROC1_VOSEL1, &raw[1]) &&
	    !regmap_read(pmic, MT6359_LDO_VSRAM_PROC2_ELR, &raw[2]) &&
	    !regmap_read(pmic, MT6359_LDO_VSRAM_PROC2_VOSEL1, &raw[3])) {
		n += sysfs_emit_at(buf, n, "sram1 selector=%u monitor=%u\n",
				   raw[0] & 0x7f, raw[1] >> 8 & 0x7f);
		n += sysfs_emit_at(buf, n, "sram2 selector=%u monitor=%u\n",
				   raw[2] & 0x7f, raw[3] >> 8 & 0x7f);
	} else {
		n += sysfs_emit_at(buf, n, "sram unavailable\n");
	}
	put_device(&pdev->dev);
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

static struct attribute *cpu_attrs[] = {
	&dev_attr_clocks.attr, &dev_attr_supplies.attr, NULL
};

static const struct attribute_group cpu_group = { .attrs = cpu_attrs };

static int observe_cpu(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct cpu_view *v;
	struct resource *r;
	int i;

	if (!of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-vm-session") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-fixed-scanout"))
		return -ENODEV;
	v = devm_kzalloc(dev, sizeof(*v), GFP_KERNEL);
	if (!v)
		return -ENOMEM;
	mutex_init(&v->lock);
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
	.driver = { .name = "chopin-cpu", .of_match_table = cpu_ids },
};
module_platform_driver(cpu_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin read-only CPU and interconnect state");
