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
#include <linux/pm_qos.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/regulator/mt6315-regulator.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>

#include "chopin-cpu-rails.h"

#define PLL_PCW GENMASK(21, 0)
#define PLL_POS GENMASK(26, 24)
#define CLK_DIV GENMASK(21, 17)
#define CLK_SRC GENMASK(10, 9)
#define PMIF_STATE GENMASK(3, 1)
#define SP_HANDOFF 160
#define SP_RUN 144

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
	struct regulator *sram;
	unsigned int power_steps, max_selector, rail_checks;
	unsigned int sp_selector;
	unsigned int req_sel[2];
	bool tested, tracked, constraint[2], cooling_armed;
	struct freq_qos_request qos[2];
	struct delayed_work cooling;
	unsigned int cap, ceiling;
	int peak, cell;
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
 * channel 2, interface 6. The original AP bus driver is reserved by DT.
 * Do not reset or reconfigure the bus.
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

/* The A55 and CCI share the SP regulator. A 900 mV operating point
 * maintains 100 mV to the unchanged SRAM2 and at least 50 mV over
 * this unit's 818.75/850 mV A55 and CCI requirements.
 */
/* Full stock 4.14 16-OPP A55 table (500..2000 MHz). */
static struct cpufreq_frequency_table little_table[] = {
	{ .frequency = 500000 }, { .frequency = 600000 },
	{ .frequency = 675000 }, { .frequency = 750000 },
	{ .frequency = 850000 }, { .frequency = 925000 },
	{ .frequency = 1000000 }, { .frequency = 1075000 },
	{ .frequency = 1250000 }, { .frequency = 1350000 },
	{ .frequency = 1450000 }, { .frequency = 1525000 },
	{ .frequency = 1625000 }, { .frequency = 1725000 },
	{ .frequency = 1800000 }, { .frequency = 2000000 },
	{ .frequency = CPUFREQ_TABLE_END },
};

static struct cpufreq_frequency_table fixed_little[] = {
	{ .frequency = 1791000 }, { .frequency = CPUFREQ_TABLE_END },
};

#define OPP(mhz, sel) { .frequency = (mhz) * 1000, .driver_data = (sel) }
static struct cpufreq_frequency_table boot_table[] = {
	OPP(730, 104), OPP(902, 104), OPP(1046, 104), OPP(1162, 104),
	{ .frequency = CPUFREQ_TABLE_END },
};

/* Full stock 4.14 16-OPP tables for policy4 (CPU4..6) and policy7 (CPU7).
 * Selectors carry >=25 mV margin over stock EEM voltages (clamped to CPU_BOOT..CPU_CEILING).
 */
static struct cpufreq_frequency_table big_table[] = {
	OPP(437, 104), OPP(700, 104), OPP(902, 104), OPP(1046, 104),
	OPP(1162, 104), OPP(1335, 106), OPP(1451, 108), OPP(1537, 110),
	OPP(1624, 111), OPP(1740, 113), OPP(1855, 118), OPP(1985, 124),
	OPP(2200, 134), OPP(2354, 139), OPP(2507, 142), OPP(2600, 142),
	{ .frequency = CPUFREQ_TABLE_END },
};

static struct cpufreq_frequency_table prime_table[] = {
	OPP(659, 104), OPP(921, 104), OPP(1108, 104), OPP(1258, 104),
	OPP(1370, 106), OPP(1482, 108), OPP(1632, 111), OPP(1745, 113),
	OPP(1820, 116), OPP(1938, 122), OPP(2032, 126), OPP(2127, 130),
	OPP(2292, 136), OPP(2410, 140), OPP(2529, 142), OPP(2600, 142),
	{ .frequency = CPUFREQ_TABLE_END },
};

static int feedback(struct cpu_view *v, struct chopin_rails *actual)
{
	struct sram_state s;
	u8 sel, val, enabled;

	if (v->fault || (readl(v->infra + 0x90) & 3) || (readl(v->top + 0x110) & BIT(7)) ||
	    !(readl(v->pmif) & 1) || !(readl(v->pmif + 0x24) & BIT(6)) ||
	    !(readl(v->pmif + 0x150) & BIT(6)) || !(readl(v->pmif + 0x3b4) & 1))
		return -EIO;
	if (read_sram(v, &s) || s.sel1 != s.val1 ||
	    s.sel2 != s.val2 || s.val2 != 80)
		return -ERANGE;
	if (read_buck(v, MT6315_PP, MT6315_BUCK_TOP_ELR0, &sel) ||
	    read_buck(v, MT6315_PP, MT6315_VBUCK1_DBG0, &val) ||
	    read_buck(v, MT6315_PP, MT6315_VBUCK1_DBG4, &enabled))
		return -EIO;
	actual->cpu = val;
	actual->sram = s.val1 + SRAM_ZERO;
	if (val != sel || !(enabled & 1) || !valid_rails(*actual))
		return -ERANGE;
	v->rail_checks++;
	return 0;
}

/* Only the PP VBUCK1 selector on this slave. No access to
 * enable, mode, unlock, or standby registers. Ext-long, one byte.
 */
static int set_core(struct cpu_view *v, unsigned int sel)
{
	u32 status;

	if (sel < CPU_BOOT || sel > CPU_CEILING || v->fault ||
	    FIELD_GET(PMIF_STATE, readl(v->pmif + 0xca8)))
		return -EINVAL;
	writel(sel, v->pmif + 0xc84);
	writel(3U << 30 | BIT(29) | MT6315_PP << 24 | MT6315_BUCK_TOP_ELR0, v->pmif + 0xc80);
	udelay(5);
	return readl_poll_timeout(v->pmif + 0xca8, status, !FIELD_GET(PMIF_STATE, status),
				  5, 1000);
}

/* No clock increase until both rails report the next stable level.
 * On any ambiguous result, leave the last voltage untouched. A higher
 * than necessary voltage within this envelope is preferable to a blind
 * rollback while the CPU could still be using a faster clock.
 */
static int track_power(struct cpu_view *v, int target)
{
	struct chopin_rails actual, next;
	int i, ret, uv;

	lockdep_assert_held(&v->lock);
	ret = feedback(v, &actual);
	if (ret)
		goto fault;
	if (!v->tracked && (target != CPU_BOOT || actual.cpu != CPU_BOOT ||
			    actual.sram != CPU_BOOT + SRAM_MARGIN))
		return -ERANGE;
	for (i = 0; i < RAIL_STEPS; i++) {
		next = actual;
		ret = next_rail(&next, target);
		if (!ret)
			return 0;
		if (ret < 0 || !v->tracked || !v->sram) {
			ret = -EINVAL;
			goto fault;
		}
		if (next.sram != actual.sram) {
			uv = next.sram * CPU_UV_STEP;
			ret = regulator_set_voltage(v->sram, uv, uv);
		} else {
			ret = set_core(v, next.cpu);
		}
		if (ret)
			goto fault;
		/* Each step is no larger than 50 mV. Allow settling in
		 * both directions before comparing selector and monitor.
		 */
		usleep_range(35, 55);
		ret = feedback(v, &actual);
		if (ret || next.cpu != actual.cpu || next.sram != actual.sram) {
			ret = -EIO;
			goto fault;
		}
		v->max_selector = max_t(unsigned int, v->max_selector, actual.cpu);
		v->power_steps++;
	}
	ret = -ETIMEDOUT;
fault:
	v->fault = true;
	return ret;
}

static u32 domain_rate(struct cpu_view *v, int id)
{
	u32 pll = readl(v->pll + cluster[id].pll);
	u32 mux = readl(v->mux + cluster[id].div);

	if (!(readl(v->pll + cluster[id].pll - 4) & 1) || FIELD_GET(CLK_DIV, mux) != 8)
		return 0;
	return DIV_ROUND_CLOSEST(rate_khz(pll, mux), 1000) * 1000;
}

static int read_sp(struct cpu_view *v, unsigned int expected)
{
	struct sram_state s;
	u8 sel, val, enabled;

	if (read_sram(v, &s) || s.sel2 != 80 || s.val2 != 80)
		return -ERANGE;
	if (read_buck(v, MT6315_SP, MT6315_BUCK_TOP_ELR4, &sel) ||
	    read_buck(v, MT6315_SP, MT6315_VBUCK3_DBG0, &val) ||
	    read_buck(v, MT6315_SP, MT6315_VBUCK3_DBG4, &enabled))
		return -EIO;
	return sel == expected && val == sel && (enabled & 1) ? 0 : -ERANGE;
}

/* Only change SP VBUCK3 with the DSU at its boot rate. No LLC/CPU
 * consumer ever needs to wait for a voltage transition in steady state.
 * Changes are two 50 mV steps between fixed points with readback.
 */
static int select_sp(struct cpu_view *v, unsigned int target)
{
	u32 status;
	int rc;

	lockdep_assert_held(&v->lock);
	if ((target != SP_RUN && target != SP_HANDOFF) || v->fault ||
	    domain_rate(v, 5) != 800000 || domain_rate(v, 0) != 1791000)
		return -EINVAL;
	if (v->sp_selector != SP_RUN && v->sp_selector != SP_HANDOFF)
		return -EIO;
	while (target != v->sp_selector) {
		unsigned int step = target < v->sp_selector ? v->sp_selector - MAX_MOVE :
							    v->sp_selector + MAX_MOVE;

		if (step < SP_RUN || step > SP_HANDOFF || read_sp(v, v->sp_selector) ||
		    FIELD_GET(PMIF_STATE, readl(v->pmif + 0xca8)))
			goto fault;
		writel(step, v->pmif + 0xc84);
		writel(3U << 30 | BIT(29) | MT6315_SP << 24 | MT6315_BUCK_TOP_ELR4,
		       v->pmif + 0xc80);
		udelay(5);
		rc = readl_poll_timeout(v->pmif + 0xca8, status,
					!FIELD_GET(PMIF_STATE, status), 5, 1000);
		if (rc)
			goto fault;
		usleep_range(60, 90);
		if (read_sp(v, step))
			goto fault;
		v->sp_selector = step;
	}
	return 0;
fault:
	v->fault = true;
	return -EIO;
}

/* Never hold local_irq_save across a 20+ us PLL relock while running on a
 * sibling core in the same cluster (which stalls the bus/interconnect). Use
 * FHCTL hardware frequency hopping on the running cluster PLLs just like
 * stock 4.14, keeping the MCUCFG mux permanently on ARMPLL (src=1).
 */
/* Program a single CPU/CCI PLL via glitch-free 26 MHz intermediate mux with
 * local_irq_save so the current thread cannot be preempted or take an IRQ
 * while its own core's PLL is unlocked.
 */
static int retune_sp(struct cpu_view *v, unsigned int id, unsigned int khz)
{
	struct cpufreq_frequency_table *opp;
	void __iomem *mux, *pll;
	u32 old, saved, source, next, post, pcw;
	unsigned long flags;
	bool ok;

	lockdep_assert_held(&v->lock);
	if (id == 0) {
		if (khz != 1791000) {
			cpufreq_for_each_entry(opp, little_table)
				if (opp->frequency == khz)
					break;
			if (opp->frequency == CPUFREQ_TABLE_END)
				return -EINVAL;
		}
	} else if (id != 5 || (khz != 800000 && khz != 1700000)) {
		return -EINVAL;
	}
	old = domain_rate(v, id);
	if (!old)
		return -EIO;
	if (old == khz)
		return 0;
	if (khz > old && (v->fault || v->errors || read_sp(v, v->sp_selector)))
		return -ERANGE;
	post = khz >= 1625000 ? 0 : khz < 750000 || (id == 5 && khz == 800000) ? 2 : 1;
	pcw = div_u64((u64)khz << (14 + post), 26000);
	pll = v->pll + cluster[id].pll;
	mux = v->mux + cluster[id].div;
	source = readl(mux);
	saved = readl(pll);
	next = (saved & ~(PLL_PCW | PLL_POS | BIT(31))) |
	       FIELD_PREP(PLL_POS, post) | FIELD_PREP(PLL_PCW, pcw);
	local_irq_save(flags);
	writel(source & ~CLK_SRC, mux);
	ok = !(readl(mux) & CLK_SRC);
	if (ok) {
		writel(next, pll);
		writel(next | BIT(31), pll);
		udelay(20);
		if ((readl(pll) ^ next) & (PLL_PCW | PLL_POS)) {
			writel(saved & ~BIT(31), pll);
			writel(saved | BIT(31), pll);
			udelay(20);
			ok = false;
		}
	}
	writel(source, mux);
	if ((readl(mux) ^ source) & CLK_SRC)
		ok = false;
	local_irq_restore(flags);
	if (!ok || domain_rate(v, id) != khz) {
		v->errors++;
		return -EIO;
	}
	v->transitions++;
	return 0;
}

static bool group_parent(struct cpu_view *v, int first, int last, u32 source)
{
	int i;
	bool ok = true;

	for (i = first; i <= last; i++) {
		void __iomem *mux = v->mux + cluster[i].div;
		u32 val = readl(mux);

		writel((val & ~CLK_SRC) | FIELD_PREP(CLK_SRC, source), mux);
		if (FIELD_GET(CLK_SRC, readl(mux)) != source)
			ok = false;
	}
	return ok;
}

static bool group_program(struct cpu_view *v, int first, int last, const u32 *words)
{
	int i;

	for (i = first; i <= last; i++) {
		void __iomem *pll = v->pll + cluster[i].pll;

		writel(words[i] & ~BIT(31), pll);
		writel(words[i] | BIT(31), pll);
	}
	udelay(20);
	for (i = first; i <= last; i++)
		if ((words[i] ^ readl(v->pll + cluster[i].pll)) & (PLL_PCW | PLL_POS))
			return false;
	return true;
}

static int retune_group(struct cpu_view *v, int grp, unsigned int khz)
{
	struct cpufreq_frequency_table *opp, *table;
	int first = grp ? 4 : 1, last = grp ? 4 : 3;
	u32 before[5], after[5];
	u32 post = khz < 750000 ? 2 : khz < 1624000 ? 1 : 0;
	u32 pcw = div_u64((u64)khz << (14 + post), 26000);
	u32 old = domain_rate(v, first);
	unsigned int target_sel = CPU_BOOT, rail_sel;
	int i, ret;
	unsigned long flags;
	bool ok;

	table = !v->tracked ? boot_table : grp ? prime_table : big_table;
	if (khz != 730000) {
		cpufreq_for_each_entry(opp, table)
			if (opp->frequency == khz)
				break;
		if (opp->frequency == CPUFREQ_TABLE_END)
			return -EINVAL;
		target_sel = opp->driver_data;
	}
	for (i = first; i <= last; i++) {
		if (!old || domain_rate(v, i) != old)
			return -EIO;
		before[i] = readl(v->pll + cluster[i].pll);
		after[i] = (before[i] & ~(PLL_PCW | PLL_POS | BIT(31))) |
			   FIELD_PREP(PLL_POS, post) | FIELD_PREP(PLL_PCW, pcw);
	}
	if (khz == old)
		return 0;
	rail_sel = max(target_sel, v->req_sel[grp ^ 1]);
	if (khz > old) {
		ret = track_power(v, rail_sel);
		if (ret)
			return ret;
	}
	/* Switch all PLLs in this policy group to 26 MHz atomically under
	 * local_irq_save, relock together, then switch back to ARMPLL.
	 */
	local_irq_save(flags);
	ok = group_parent(v, first, last, 0);
	if (ok && !group_program(v, first, last, after)) {
		group_program(v, first, last, before);
		ok = false;
	}
	if (!group_parent(v, first, last, 1))
		ok = false;
	local_irq_restore(flags);
	for (i = first; i <= last; i++)
		if (domain_rate(v, i) != khz)
			ok = false;
	if (!ok) {
		v->errors++;
		return -EIO;
	}
	v->req_sel[grp] = target_sel;
	v->transitions++;
	/* The clock is already committed. Report it accurately even if the
	 * following voltage reduction fails. Block all further increases.
	 */
	if (khz < old && v->tracked && !v->fault &&
	    track_power(v, max(v->req_sel[0], v->req_sel[1])))
		v->errors++;
	return 0;
}

static unsigned int policy_get(unsigned int cpu)
{
	struct cpu_view *v = cpufreq_get_driver_data();

	guard(mutex)(&v->lock);
	return domain_rate(v, cpu < 4 ? 0 : cpu < 7 ? 1 : 4);
}

static int sample_heat(int *peak, int *cell)
{
	static const char * const zones[] = {
		"lvts-big0", "lvts-big1", "lvts-big2", "lvts-big3",
		"lvts-little0", "lvts-little1", "lvts-little2", "lvts-little3",
	};
	struct power_supply *psy;
	union power_supply_propval t;
	int ret, i;

	*peak = 0;
	*cell = 0;
	psy = power_supply_get_by_name("battery");
	if (!psy)
		return -ENODEV;
	ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_TEMP, &t);
	power_supply_put(psy);
	if (ret || t.intval <= 0)
		return -EIO;
	*cell = t.intval;
	for (i = 0; i < ARRAY_SIZE(zones); ++i) {
		struct thermal_zone_device *tz = thermal_zone_get_zone_by_name(zones[i]);
		int temp;

		if (IS_ERR(tz) || thermal_zone_get_temp(tz, &temp) || temp <= 0)
			return -EIO;
		*peak = max(*peak, temp);
	}
	return 0;
}

/* The ROM's EMERGENCY / CRITICAL values are 100/90 C. No intermediate
 * lab-specific performance caps. Keep a fault path for lost feedback.
 */
static void cool_big(struct work_struct *work)
{
	struct cpu_view *v = container_of(to_delayed_work(work), struct cpu_view, cooling);
	unsigned int cap, prev;
	int peak, cell, ret, g;

	ret = sample_heat(&peak, &cell);
	mutex_lock(&v->lock);
	if (v->stopping) {
		mutex_unlock(&v->lock);
		return;
	}
	v->peak = peak;
	v->cell = cell;
	prev = READ_ONCE(v->cap);
	cap = v->ceiling;
#ifdef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
	if (v->fault || v->errors)
		cap = 730000;
#else
	if (ret || v->fault || v->errors || peak >= 100000 || (prev == 730000 && peak >= 90000))
		cap = 730000;
#endif
	mutex_unlock(&v->lock);
	if (cap != prev) {
		bool ok = true;

		for (g = 0; g < 2; g++)
			if (v->constraint[g] && freq_qos_update_request(&v->qos[g], cap) < 0)
				ok = false;
		if (ok)
			WRITE_ONCE(v->cap, cap);
	}
	queue_delayed_work(system_freezable_wq, &v->cooling, msecs_to_jiffies(100));
}

static int policy_init(struct cpufreq_policy *p)
{
	struct cpu_view *v = cpufreq_get_driver_data();
	int first, last, grp = -1, i, ret;

	if (p->cpu >= 8)
		return -EINVAL;
	if (p->cpu < 4) {
		first = 0;
		last = 3;
		p->freq_table = v->tracked ? little_table : fixed_little;
		p->cpuinfo.transition_latency = 100000;
		p->transition_delay_us = 5000;
	} else if (p->cpu < 7) {
		first = 4;
		last = 6;
		grp = 0;
		p->freq_table = v->tracked ? big_table : boot_table;
		p->cpuinfo.transition_latency = v->tracked ? 1500000 : 100000;
		p->transition_delay_us = v->tracked ? 4800 : 5000;
	} else {
		first = 7;
		last = 7;
		grp = 1;
		p->freq_table = v->tracked ? prime_table : boot_table;
		p->cpuinfo.transition_latency = v->tracked ? 1500000 : 100000;
		p->transition_delay_us = v->tracked ? 4800 : 5000;
	}
	for (i = first; i <= last; i++)
		cpumask_set_cpu(i, p->cpus);
	p->driver_data = v;
	if (grp >= 0 && v->tracked) {
		v->cap = 1162000;
		ret = freq_qos_add_request(&p->constraints, &v->qos[grp], FREQ_QOS_MAX, v->cap);
		if (ret < 0)
			return ret;
		v->constraint[grp] = true;
	}
	return 0;
}

static void policy_ready(struct cpufreq_policy *p)
{
	struct cpu_view *v = p->driver_data;

	if (p->cpu >= 4 && (v->constraint[0] || v->constraint[1]) && !v->cooling_armed) {
		v->cooling_armed = true;
		queue_delayed_work(system_freezable_wq, &v->cooling, 0);
	}
}

static void policy_exit(struct cpufreq_policy *p)
{
	struct cpu_view *v = p->driver_data;
	int grp = p->cpu < 4 ? -1 : p->cpu < 7 ? 0 : 1;

	if (grp >= 0 && v->constraint[grp]) {
		if (v->cooling_armed) {
			cancel_delayed_work_sync(&v->cooling);
			v->cooling_armed = false;
		}
		freq_qos_remove_request(&v->qos[grp]);
		v->constraint[grp] = false;
	}
}

static int policy_target(struct cpufreq_policy *p, unsigned int index)
{
	struct cpu_view *v = p->driver_data;
	u32 rate = p->freq_table[index].frequency;

	guard(mutex)(&v->lock);
	if (p->cpu < 4) {
		if (v->stopping)
			return -EBUSY;
		return retune_sp(v, 0, rate);
	}
	if ((v->stopping || v->errors || v->fault) && rate > 730000)
		return -EIO;
	return retune_group(v, p->cpu < 7 ? 0 : 1, rate);
}

static int initial_check(struct cpu_view *v)
{
	struct chopin_rails r;
	int i;

	guard(mutex)(&v->lock);
	if (num_possible_cpus() != 8 || domain_rate(v, 0) != 1791000 ||
	    domain_rate(v, 5) != 800000 || v->stopping || v->errors)
		return -ENODEV;
	for (i = 1; i <= 4; i++)
		if (domain_rate(v, i) != 730000)
			return -ENODEV;
	if (feedback(v, &r) || r.cpu != CPU_BOOT || r.sram != CPU_BOOT + SRAM_MARGIN)
		return -ERANGE;
	return read_sp(v, SP_HANDOFF);
}

static ssize_t policy_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cpu_view *v = dev_get_drvdata(dev);

	guard(mutex)(&v->lock);
	return sysfs_emit(buf, "registered=%u changes=%u errors=%u fault=%u tested=%u tracked=%u steps=%u checks=%u max_sel=%u cap=%u ceiling=%u peak=%d cell=%d sp_uV=%u\n",
			  READ_ONCE(v->registered), v->transitions, v->errors, v->fault,
			  v->tested, v->tracked, v->power_steps, v->rail_checks, v->max_selector,
			  READ_ONCE(v->cap), v->ceiling, v->peak, v->cell, v->sp_selector * CPU_UV_STEP);
}

static int check_supply_control(struct cpu_view *v)
{
	int peak, cell, rc;

#ifndef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
	if (sample_heat(&peak, &cell) || peak >= 100000)
		return -EAGAIN;
#else
	(void)sample_heat(&peak, &cell);
#endif
	guard(mutex)(&v->lock);
	if (!v->sram || regulator_get_voltage(v->sram) != 750000)
		return -ENODEV;
	/* At 730 MHz only. Return both selectors to the original values
	 * before allowing the governor to request any other voltage.
	 */
	v->tracked = true;
	rc = track_power(v, CPU_BOOT + 4);
	if (!rc)
		rc = track_power(v, CPU_BOOT);
	v->tracked = false;
	v->tested = !rc;
	return rc;
}

static ssize_t policy_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	struct cpu_view *v = dev_get_drvdata(dev);
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	guard(mutex)(&v->register_lock);
	if (v->registered && v->tracked && sysfs_streq(buf, "normal")) {
		guard(mutex)(&v->lock);
		if (v->errors || v->fault || !v->tested ||
		    !(v->constraint[0] && v->constraint[1]) ||
		    v->max_selector < 113 || v->stopping)
			return -EAGAIN;
		v->ceiling = 2600000;
		return count;
	}
	if (v->registered)
		return -EALREADY;
	ret = initial_check(v);
	if (ret)
		return ret;
	if (sysfs_streq(buf, "rail-test") && !v->tested) {
		ret = check_supply_control(v);
		return ret ? ret : count;
	}
	if (sysfs_streq(buf, "performance") && !v->tested) {
		ret = check_supply_control(v);
		if (ret)
			return ret;
	}
	if (!sysfs_streq(buf, "start") && !(v->tested && (sysfs_streq(buf, "balanced") ||
							sysfs_streq(buf, "performance"))))
		return -EINVAL;
	v->tracked = !sysfs_streq(buf, "start");
	v->ceiling = !v->tracked ? 1162000 : sysfs_streq(buf, "performance") ? 2600000 : 1740000;
	if (v->tracked) {
		guard(mutex)(&v->lock);
		ret = select_sp(v, SP_RUN);
		if (ret)
			return ret;
		ret = retune_sp(v, 5, 1700000);
		if (ret) {
			select_sp(v, SP_HANDOFF);
			return ret;
		}
	}
	v->driver = (struct cpufreq_driver){
		.name = "chopin",
		.flags = CPUFREQ_HAVE_GOVERNOR_PER_POLICY | CPUFREQ_CONST_LOOPS,
		.driver_data = v,
		.init = policy_init,
		.ready = policy_ready,
		.exit = policy_exit,
		.get = policy_get,
		.verify = cpufreq_generic_frequency_table_verify,
		.target_index = policy_target,
	};
	ret = cpufreq_register_driver(&v->driver);
	if (ret) {
		guard(mutex)(&v->lock);
		if (v->tracked) {
			retune_sp(v, 0, 1791000);
			retune_sp(v, 5, 800000);
			select_sp(v, SP_HANDOFF);
		}
		return ret;
	}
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
	if (v->registered) {
		retune_group(v, 0, 730000);
		retune_group(v, 1, 730000);
		if (v->tracked) {
			retune_sp(v, 0, 1791000);
			retune_sp(v, 5, 800000);
			select_sp(v, SP_HANDOFF);
		}
	}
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
	v->sp_selector = SP_HANDOFF;
	v->req_sel[0] = CPU_BOOT;
	v->req_sel[1] = CPU_BOOT;
	INIT_DELAYED_WORK(&v->cooling, cool_big);
	v->sram = devm_regulator_get_optional(dev, "sram");
	if (IS_ERR(v->sram))
		return dev_err_probe(dev, PTR_ERR(v->sram), "missing A78 SRAM supply\n");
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
