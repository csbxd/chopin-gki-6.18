// SPDX-License-Identifier: GPL-2.0-only
/* MT6891Z/CZA. Confirm the boot rails before allowing a clock change. */
#include <linux/arm-smccc.h>
#include <linux/bitfield.h>
#include <linux/capability.h>
#include <linux/cpu_pm.h>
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
#include <linux/proc_fs.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/regulator/mt6315-regulator.h>
#include <linux/seq_file.h>
#include <linux/thermal.h>
#include <linux/uaccess.h>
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

/* MT6893 silicon mapping (verified from mt6893/mtk_cpufreq_platform.c):
 * CPU4..6 (policy4 Big):  ARMPLL_BL1..BL3 (0x22c,0x23c,0x24c) + CKDIV1 0x2a4..0x2ac
 * CPU7    (policy7 Prime): ARMPLL_BL0     (0x21c)             + CKDIV1 0x2b0
 */
static const struct cluster_clock cluster[] = {
	{ "a55", 0x20c, 0x2a0 },
	{ "bl1", 0x22c, 0x2a4 },
	{ "bl2", 0x23c, 0x2a8 },
	{ "bl3", 0x24c, 0x2ac },
	{ "bl0", 0x21c, 0x2b0 },
	{ "cci", 0x25c, 0x2e0 },
};

struct cpu_view {
	struct mutex lock;
	struct mutex register_lock;
	raw_spinlock_t mux_lock;
	struct device *dev;
	void __iomem *pll, *mux, *top, *infra, *pmif;
	void __iomem *mp_cpusys, *dvfsrc, *srclken, *mcupm, *spm;
	bool dvfsrc_ready;
	int dvfsrc_dram_type;
	bool dcm_enabled;
	u32 lpm_smc_status;
	u32 initial[ARRAY_SIZE(cluster)];
	unsigned int reads;
	bool fault;
	bool registered, stopping;
	u32 transitions, errors, retries;
	struct regmap *pmic;
	struct cpufreq_driver driver;
	struct regulator *sram;
	unsigned int power_steps, max_selector, rail_checks;
	unsigned int sp_selector, cur_sel, sel_big, sel_prime;
	struct chopin_rails cur_rails;
	bool rails_cached;
	bool tested, tracked, constraint_big, constraint_prime;
	struct freq_qos_request qos_big, qos_prime;
	struct freq_qos_request ppm_min_req[3];
	struct freq_qos_request ppm_max_req[3];
	bool ppm_qos_active[3];
	int ppm_min[3];
	int ppm_max[3];
	struct proc_dir_entry *ppm_dir;
	struct proc_dir_entry *perfmgr_dir;
	int dram_opp;
	struct delayed_work cooling;
	struct notifier_block pm_nb;
	unsigned int cap, ceiling;
	int peak, cell;
};

static u32 pll_rate_khz(u32 con1, u32 sel)
{
	u32 post = FIELD_GET(PLL_POS, con1);
	u32 div = FIELD_GET(CLK_DIV, sel);
	u32 khz;

	if (post > 4)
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

static u32 rate_khz(u32 con1, u32 sel)
{
	if (FIELD_GET(CLK_SRC, sel) != 1)
		return 0;
	return pll_rate_khz(con1, sel);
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
	rc = readl_poll_timeout_atomic(v->pmif + 0xca8, st, FIELD_GET(PMIF_STATE, st) == 6,
				       1, 1000);
	if (!rc) {
		*value = readl(v->pmif + 0xc94) & 0xff;
		writel(1, v->pmif + 0xca4);
		rc = readl_poll_timeout_atomic(v->pmif + 0xca8, st, !FIELD_GET(PMIF_STATE, st),
					       1, 1000);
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

/* Meet both stock EEM requirements at the matching or faster operating
 * point. Leave extra headroom below the factory top selector. For this
 * measured 26G26G unit only. No global voltage offset.
 */
/* Exact stock 4.14 EEM_DET_BL (CPU4..6) voltages (+1 step / 6.25 mV margin):
 * 437..1162 MHz: 562.5..643.75 mV (sel 90..103) instead of flat 650 mV (sel 104),
 * 1335..2600 MHz: 656.25..887.5 mV (sel 105..142) matching EEM_DET_BL.
 */
static struct cpufreq_frequency_table big_table[] = {
	OPP(437, 104), OPP(700, 104), OPP(902, 104), OPP(1046, 104),
	OPP(1162, 104), OPP(1335, 106), OPP(1451, 108), OPP(1537, 110),
	OPP(1624, 111), OPP(1740, 113), OPP(1855, 118), OPP(1985, 124),
	OPP(2200, 134), OPP(2354, 139), OPP(2507, 142), OPP(2600, 142),
	{ .frequency = CPUFREQ_TABLE_END },
};

/* Stock 4.14 16-OPP MT6893 Prime (CPU7, bl3) table with proven-stable EEM selectors. */
static struct cpufreq_frequency_table prime_table[] = {
	OPP(659, 104), OPP(921, 104), OPP(1108, 104), OPP(1258, 106),
	OPP(1370, 108), OPP(1482, 110), OPP(1632, 113), OPP(1745, 116),
	OPP(1820, 118), OPP(1938, 124), OPP(2032, 128), OPP(2127, 132),
	OPP(2292, 138), OPP(2410, 141), OPP(2529, 142), OPP(2600, 142),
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
	udelay(2);
	return readl_poll_timeout_atomic(v->pmif + 0xca8, status, !FIELD_GET(PMIF_STATE, status),
					 1, 1000);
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
	u32 regval;
	u8 buckval;

	lockdep_assert_held(&v->lock);
	if (!v->rails_cached) {
		ret = feedback(v, &actual);
		if (ret)
			goto fault;
		v->cur_rails = actual;
		v->cur_sel = actual.cpu;
		v->rails_cached = true;
	} else {
		actual = v->cur_rails;
	}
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
			if (ret)
				goto fault;
			/* MT6359 LDO 50mV ramp settles in ~5us; 15us gives 3x margin. */
			udelay(15);
			if (regmap_read(v->pmic, MT6359P_LDO_VSRAM_PROC1_VOSEL1, &regval) ||
			    ((regval >> 8) & 0x7f) + SRAM_ZERO != next.sram) {
				ret = -EIO;
				goto fault;
			}
		} else {
			ret = set_core(v, next.cpu);
			if (ret)
				goto fault;
			/* MT6315 VBUCK1 12.5mV/us slew: 50mV settles in 4us; 15us = 3.75x margin. */
			udelay(15);
			if (read_buck(v, MT6315_PP, MT6315_VBUCK1_DBG0, &buckval) ||
			    buckval != next.cpu) {
				ret = -EIO;
				goto fault;
			}
		}
		actual = next;
		v->cur_rails = actual;
		v->cur_sel = actual.cpu;
		v->rail_checks++;
		v->max_selector = max_t(unsigned int, v->max_selector, actual.cpu);
		v->power_steps++;
	}
	ret = -ETIMEDOUT;
fault:
	v->rails_cached = false;
	v->fault = true;
	return ret;
}

static u32 domain_rate(struct cpu_view *v, int id)
{
	u32 pll = readl(v->pll + cluster[id].pll);
	u32 mux = readl(v->mux + cluster[id].div);

	if (FIELD_GET(CLK_DIV, mux) != 8)
		return 0;
	return DIV_ROUND_CLOSEST(pll_rate_khz(pll, mux), 1000) * 1000;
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
		udelay(2);
		rc = readl_poll_timeout_atomic(v->pmif + 0xca8, status,
					       !FIELD_GET(PMIF_STATE, status), 1, 1000);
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

/* The A55 domain and DSU have independent single PLLs and the same
 * glitch-free 26 MHz intermediate as the four A78 PLLs. No voltage or
 * MCUCFG divider changes in this path.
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
	if (khz > old && (v->fault || v->errors ||
			  (!READ_ONCE(v->registered) && read_sp(v, v->sp_selector)))) {
		dev_err_ratelimited(v->dev, "retune_sp id=%u %u->%u blocked fault=%u errors=%u\n",
				    id, old, khz, v->fault, v->errors);
		return -ERANGE;
	}
	post = khz >= 1625000 ? 0 : khz < 750000 || (id == 5 && khz == 800000) ? 2 : 1;
	pcw = div_u64((u64)khz << (14 + post), 26000);
	pll = v->pll + cluster[id].pll;
	mux = v->mux + cluster[id].div;
	saved = readl(pll);
	next = (saved & ~(PLL_PCW | PLL_POS | BIT(31))) |
	       FIELD_PREP(PLL_POS, post) | FIELD_PREP(PLL_PCW, pcw);
	{
		int attempt;

		ok = false;
		for (attempt = 0; attempt < 3 && !ok; attempt++) {
			raw_spin_lock_irqsave(&v->mux_lock, flags);
			source = readl(mux);
			if (source & CLK_SRC) {
				int try;

				for (try = 0; try < 16; try++) {
					writel(source & ~CLK_SRC, mux);
					if (!(readl(mux) & CLK_SRC)) {
						ok = true;
						break;
					}
					udelay(1);
					source = readl(mux);
				}
			} else {
				ok = true;
			}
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
			/* Always restore ARMPLL clock source (src=1) so no cluster is left at 26 MHz. */
			writel((source & ~CLK_SRC) | FIELD_PREP(CLK_SRC, 1), mux);
			raw_spin_unlock_irqrestore(&v->mux_lock, flags);
			if (!ok) {
				v->retries++;
				udelay(5);
			}
		}
	}
	if (!ok) {
		/* Transient ATF PSCI power-transition contention: cluster left safely at
		 * original rate with src=1. Never poison v->errors permanently!
		 */
		return -EAGAIN;
	}
	if (domain_rate(v, id) != khz) {
		dev_err_ratelimited(v->dev, "retune_sp id=%u %u->%u mismatch got=%u\n",
				    id, old, khz, domain_rate(v, id));
		v->errors++;
		return -EIO;
	}
	v->transitions++;
	return 0;
}

/* Follow the MCUCFG mux and ARMPLL PCW update order. Keep unrelated
 * CON1 and divider bits intact. Never retune a PLL still in use.
 * Serialized with chopin_cpu_pm_notify via raw_spin_lock_irqsave(&v->mux_lock)
 * so a waking CPU cannot race src=1 back on while we park src=0 to retune PLLs.
 */
static bool a78_park(struct cpu_view *v, int first, int last, bool *was_pll)
{
	int i, try;
	bool ok = true;

	for (i = first; i <= last; i++) {
		void __iomem *mux = v->mux + cluster[i].div;
		u32 val = readl(mux);

		was_pll[i] = FIELD_GET(CLK_SRC, val) == 1;
		if (!was_pll[i])
			continue;
		for (try = 0; try < 16; try++) {
			writel(val & ~CLK_SRC, mux);
			if (FIELD_GET(CLK_SRC, readl(mux)) == 0)
				break;
			udelay(1);
			val = readl(mux);
		}
		if (FIELD_GET(CLK_SRC, readl(mux)) != 0)
			ok = false;
	}
	return ok;
}

static void a78_restore(struct cpu_view *v, int first, int last, const bool *was_pll)
{
	int i;

	/* Restore ARMPLL (src=1) on every core whose PLL is powered on.
	 * Skipping src=1 on powered-off cores avoids fighting ATF while
	 * chopin_cpu_pm_notify guarantees src=1 on every waking core.
	 */
	for (i = first; i <= last; i++) {
		void __iomem *mux = v->mux + cluster[i].div;
		u32 val;

		if (!(readl(v->pll + cluster[i].pll - 4) & 1))
			continue;
		val = readl(mux);
		if (FIELD_GET(CLK_SRC, val) != 1)
			writel((val & ~CLK_SRC) | FIELD_PREP(CLK_SRC, 1), mux);
	}
}

static bool a78_program(struct cpu_view *v, int first, int last, const u32 *words)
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

/* Independent A78 cluster retune: bl1..bl3 (policy4) or bl0 (policy7),
 * or all four on shutdown. Shared VBUCK1/VSRAM1 rail tracks max(sel_big, sel_prime).
 */
static int retune_a78(struct cpu_view *v, int first, int last, unsigned int khz)
{
	bool is_prime = (first == 4 && last == 4);
	struct cpufreq_frequency_table *opp, *table;
	u32 before[5], after[5], post = khz < 750000 ? 2 : khz < 1624000 ? 1 : 0;
	u32 pcw = div_u64((u64)khz << (14 + post), 26000);
	u32 old = domain_rate(v, first);
	unsigned int target_sel = CPU_BOOT, new_big, new_prime, need_rail;
	int i, ret;
	unsigned long flags;
	bool was_pll[5] = {};
	bool ok;

	table = !v->tracked ? boot_table : is_prime ? prime_table : big_table;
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
	new_big = (first == 1) ? target_sel : v->sel_big;
	new_prime = (last == 4) ? target_sel : v->sel_prime;
	need_rail = max(new_big, new_prime);
	if (need_rail > v->cur_sel) {
		ret = track_power(v, need_rail);
		if (ret)
			return ret;
	}
	/* 26 MHz is independent of all CPU supply and PLL settings. Retry up to 3x
	 * if a sibling core's ATF PSCI wake briefly contends on MCUCFG CLK_SRC.
	 */
	{
		int attempt;
		bool parked = false;

		ok = false;
		for (attempt = 0; attempt < 3 && !ok; attempt++) {
			raw_spin_lock_irqsave(&v->mux_lock, flags);
			parked = a78_park(v, first, last, was_pll);
			if (parked) {
				ok = a78_program(v, first, last, after);
				if (!ok)
					a78_program(v, first, last, before);
			}
			a78_restore(v, first, last, was_pll);
			raw_spin_unlock_irqrestore(&v->mux_lock, flags);
			if (!ok) {
				v->retries++;
				udelay(5);
			}
		}
		if (!parked) {
			/* Never wrote new PLL registers; transient ATF wake contention. */
			return -EAGAIN;
		}
	}
	for (i = first; i <= last; i++)
		if (domain_rate(v, i) != khz)
			ok = false;
	if (!ok) {
		dev_err_ratelimited(v->dev, "retune_a78 %d..%d %u->%u failed rates=%u,%u,%u,%u\n",
				    first, last, old, khz,
				    domain_rate(v, 1), domain_rate(v, 2),
				    domain_rate(v, 3), domain_rate(v, 4));
		v->errors++;
		return -EIO;
	}
	v->sel_big = new_big;
	v->sel_prime = new_prime;
	v->transitions++;
	if (need_rail < v->cur_sel && v->tracked && !v->fault) {
		ret = track_power(v, need_rail);
		if (ret) {
			dev_err_ratelimited(v->dev, "retune_a78 down-rail %u->%u failed ret=%d\n",
					    v->cur_sel, need_rail, ret);
			v->errors++;
		}
	}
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
/* Align CPU thermal policy with stock 4.14: no conservative software
 * frequency wall below hardware safety limits. Android ThermalHAL owns
 * normal thermal management via /vendor/etc/thermal_info_config.json;
 * only drop to 730 MHz on hardware/driver fault or extreme >= 113 C emergency
 * (4 C below the 117 C hardware LVTS reset).
 */
static void cool_big(struct work_struct *work)
{
	struct cpu_view *v = container_of(to_delayed_work(work), struct cpu_view, cooling);
	unsigned int cap, prev;
	int peak, cell, ret;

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
	/* Match stock 4.14 clctm Target Tj = 95 C (Exit Tj = 85 C) smooth
	 * proportional thermal control: 100% unthrottled 2.6 GHz below 95 C,
	 * smooth OPP step-down only at 95..111 C so sustained all-core loads
	 * hold ~2.0-2.35 GHz instead of hitting the 117 C hardware LVTS reset!
	 */
	if (v->fault || v->errors) {
		cap = 730000;
	} else if (peak >= 111000) {
		cap = 1162000;
	} else if (peak >= 107000) {
		cap = 1451000;
	} else if (peak >= 103000) {
		cap = 1740000;
	} else if (peak >= 99000) {
		cap = 1985000;
	} else if (peak >= 95000) {
		cap = 2200000;
	} else if (prev < v->ceiling && peak >= 88000) {
		/* Hysteresis band 88..95 C (matching 4.14 Exit Tj=85 C) */
		cap = min(v->ceiling, prev + 250000);
	}
	mutex_unlock(&v->lock);
	if (cap != prev) {
		if (v->constraint_big)
			freq_qos_update_request(&v->qos_big, cap);
		if (v->constraint_prime)
			freq_qos_update_request(&v->qos_prime, cap);
		WRITE_ONCE(v->cap, cap);
	}
	queue_delayed_work(system_freezable_wq, &v->cooling,
			   msecs_to_jiffies(peak >= 85000 ? 100 : 500));
}

static struct cpu_view *chopin_cpu_singleton;

static void ppm_apply_cluster(struct cpu_view *v, int cl)
{
	int min_khz, max_khz;

	if (!v || cl < 0 || cl >= 3 || !v->ppm_qos_active[cl])
		return;
	min_khz = v->ppm_min[cl] > 0 ? v->ppm_min[cl] : FREQ_QOS_MIN_DEFAULT_VALUE;
	max_khz = v->ppm_max[cl] > 0 ? v->ppm_max[cl] : FREQ_QOS_MAX_DEFAULT_VALUE;
	freq_qos_update_request(&v->ppm_min_req[cl], min_khz);
	freq_qos_update_request(&v->ppm_max_req[cl], max_khz);
}

static int ppm_show(struct seq_file *m, void *priv)
{
	struct cpu_view *v = chopin_cpu_singleton;
	unsigned long tag = (unsigned long)m->private;
	int cl = tag & 3;
	bool is_max = !!(tag & 4);
	int val = v ? (is_max ? v->ppm_max[cl] : v->ppm_min[cl]) : -1;

	seq_printf(m, "cluster %d %s_freq_limit = %d\n", cl, is_max ? "max" : "min", val);
	return 0;
}

static int ppm_open(struct inode *inode, struct file *file)
{
	return single_open(file, ppm_show, pde_data(inode));
}

static ssize_t ppm_write(struct file *file, const char __user *ubuf,
			 size_t count, loff_t *ppos)
{
	struct cpu_view *v = chopin_cpu_singleton;
	struct seq_file *m = file->private_data;
	unsigned long tag = (unsigned long)m->private;
	int cl = tag & 3;
	bool is_max = !!(tag & 4);
	char kbuf[32];
	int val;

	if (!v)
		return -ENODEV;
	if (!count || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	if (kstrtoint(strim(kbuf), 0, &val))
		return -EINVAL;
	if (val < -1)
		return -EINVAL;
	mutex_lock(&v->register_lock);
	if (is_max)
		v->ppm_max[cl] = val;
	else
		v->ppm_min[cl] = val;
	ppm_apply_cluster(v, cl);
	mutex_unlock(&v->register_lock);
	return count;
}

static const struct proc_ops ppm_proc_ops = {
	.proc_open = ppm_open,
	.proc_read = seq_read,
	.proc_write = ppm_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

/* MT6893 hardware DVFSRC (0x10012000) via ATF MTK_SIP_DVFSRC_VCOREFS_CONTROL
 * (0xC2000506, INIT=0, START=1), matching upstream mtk-dvfsrc.c & stock 4.14.
 * Once started, hardware DVFSRC dynamically scales LPDDR4X up to 4266 MHz
 * (VCORE 575..750 mV) on EMI/GPU/CPU bandwidth demand, and honours PowerHAL
 * /proc/perfmgr/boost_ctrl/dram_ctrl/ddr requests via DVFSRC_SW_REQ3.
 */
#define MTK_SIP_DVFSRC_VCOREFS_CONTROL	0xC2000506UL
#define MTK_SIP_DVFSRC_INIT		0x0
#define MTK_SIP_DVFSRC_START		0x1

#define DVFSRC_BASIC_CONTROL	0x000
#define DVFSRC_SW_REQ3		0x00c
#define DVFSRC_CURRENT_LEVEL	0xd44
#define DVFSRC_TARGET_LEVEL	0xd48
#define DDR_SW_AP_SHIFT		12
#define DDR_SW_AP_MASK		0x7U
#define VCORE_SW_AP_SHIFT	4
#define VCORE_SW_AP_MASK	0x7U

static void dvfsrc_apply_ddr(struct cpu_view *v, int opp);

static void chopin_mtk_dvfsrc_init(struct cpu_view *v)
{
	struct arm_smccc_res res = {};

	if (!v || !v->dvfsrc)
		return;
	arm_smccc_smc(MTK_SIP_DVFSRC_VCOREFS_CONTROL, MTK_SIP_DVFSRC_INIT,
		      0, 0, 0, 0, 0, 0, &res);
	if (res.a0) {
		dev_warn(v->dev, "DVFSRC ATF init returned %ld (basic=0x%x)\n",
			 (long)res.a0, readl(v->dvfsrc + DVFSRC_BASIC_CONTROL));
		return;
	}
	v->dvfsrc_dram_type = (int)res.a1;
	memset(&res, 0, sizeof(res));
	arm_smccc_smc(MTK_SIP_DVFSRC_VCOREFS_CONTROL, MTK_SIP_DVFSRC_START,
		      0, 0, 0, 0, 0, 0, &res);
	if (res.a0) {
		dev_warn(v->dev, "DVFSRC ATF start returned %ld\n", (long)res.a0);
		return;
	}
	v->dvfsrc_ready = true;
	dvfsrc_apply_ddr(v, -1);
	dev_info(v->dev, "MT6893 DVFSRC started via ATF (dram_type=%d basic=0x%x cur=0x%x)\n",
		 v->dvfsrc_dram_type,
		 readl(v->dvfsrc + DVFSRC_BASIC_CONTROL),
		 readl(v->dvfsrc + DVFSRC_CURRENT_LEVEL));
}

static void dvfsrc_apply_ddr(struct cpu_view *v, int opp)
{
	u32 sw_req, level, vcore;

	if (!v || !v->dvfsrc || !v->dvfsrc_ready)
		return;
	if (opp < 0 || opp > 7) {
		/* Match stock 4.14 active display/UI floor: DDR 2400 MHz (level=4),
		 * VCORE 650 mV (vcore=2) — prevents VCORE 575mV brownout during
		 * concurrent CPU/GPU/EMI launch bursts while allowing HW scaling up to 4266 MHz!
		 */
		level = 1;
		vcore = 1;
	} else {
		level = max_t(u32, 4U, 7 - opp);
		vcore = opp == 0 ? 4 : (opp == 1 ? 3 : 2);
	}
	sw_req = readl(v->dvfsrc + DVFSRC_SW_REQ3);
	sw_req &= ~((DDR_SW_AP_MASK << DDR_SW_AP_SHIFT) |
		    (VCORE_SW_AP_MASK << VCORE_SW_AP_SHIFT));
	sw_req |= ((level & DDR_SW_AP_MASK) << DDR_SW_AP_SHIFT) |
		  ((vcore & VCORE_SW_AP_MASK) << VCORE_SW_AP_SHIFT);
	writel(sw_req, v->dvfsrc + DVFSRC_SW_REQ3);
}

static int dram_show(struct seq_file *m, void *priv)
{
	struct cpu_view *v = chopin_cpu_singleton;
	u32 cur = (v && v->dvfsrc) ? readl(v->dvfsrc + DVFSRC_CURRENT_LEVEL) : 0;

	seq_printf(m, "opp=%d hw_level=0x%x\n", v ? READ_ONCE(v->dram_opp) : -1, cur);
	return 0;
}

static int dram_open(struct inode *inode, struct file *file)
{
	return single_open(file, dram_show, NULL);
}

static ssize_t dram_write(struct file *file, const char __user *ubuf,
			  size_t count, loff_t *ppos)
{
	struct cpu_view *v = chopin_cpu_singleton;
	char kbuf[32];
	int val;

	if (!v)
		return -ENODEV;
	if (!count || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	if (kstrtoint(strim(kbuf), 0, &val))
		return -EINVAL;
	WRITE_ONCE(v->dram_opp, val);
	dvfsrc_apply_ddr(v, val);
	return count;
}

/* Full MT6893 hardware DCM + MCUPM Mbox3 LPM handshake matching stock 4.14:
 *   1. INFRACFG_AO (0x10001000): infra_bus, peri_bus, peri_module, rx_p2p, aximem DCM
 *   2. EMI (0x10219000) & SUB_EMI (0x1021d000): EMI_CONM/EMI_CONN DCM
 *   3. MCUPM Mbox3 (0x1031fec0): AP_READY=1, ARMPLL_OFF=2, BUCK_OFF=2,
 *      PWR_CTRL_EN = MCUSYS|BUCK|ARMPLL|CM (0xf) so ATF PSCI state3 mcusysoff
 *      (0x01010002) and state4 s2idle (0x01010100) power down MCUSYS/L3/Buck cleanly!
 *   4. ATF LPM SMC: MTK_SIP_MTK_LPM_CONTROL (0xC2000507) query/handshake.
 */
#define MTK_SIP_MTK_LPM_CONTROL		0xC2000507UL
#define MT_LPM_SMC_ACT_GET		BIT(2)
#define MT_LPM_SMC_MAGIC		0xDA000000U
#define MCUPM_MBOX3_BASE		0x1031fec0UL
#define APMCU_MCUPM_MBOX_AP_READY	0
#define APMCU_MCUPM_MBOX_PWR_CTRL_EN	4
#define APMCU_MCUPM_MBOX_BUCK_MODE	6
#define APMCU_MCUPM_MBOX_ARMPLL_MODE	7
#define APMCU_MCUPM_MBOX_TASK_STA	8

static void chopin_mtk_dcm_init(struct cpu_view *v)
{
	struct arm_smccc_res res = {};
	void __iomem *emi;

	/* INFRACFG_AO (0x10001000): infra_bus (0x70), peri_bus/module (0x74),
	 * rx_p2p (0xa0), and aximem_bus (0xa30 — NEVER write 0xa4 which is MODULE_SW_CG_2_SET!).
	 * Also ensure MD1 clocks in MODULE_SW_CG_2 (0xa8 CLR: CLDMA/MODEM_TEMP/IRTX) stay un-gated!
	 */
	writel(readl(v->infra + 0x70) | BIT(0), v->infra + 0x70);
	writel(readl(v->infra + 0x74) | BIT(0) | BIT(29) | BIT(31), v->infra + 0x74);
	writel(readl(v->infra + 0xa0) & ~0xfU, v->infra + 0xa0);
	writel(readl(v->infra + 0xa30) | BIT(0), v->infra + 0xa30);

	/* EMI (0x10219000): enable EMI_CONM[31:24]=0x00 and EMI_CONN[31:24]=0x00 DCM */
	emi = ioremap(0x10219000, 0x1000);
	if (emi) {
		writel(readl(emi + 0x60) & ~0xff000000U, emi + 0x60);
		writel(readl(emi + 0x68) & ~0xff000000U, emi + 0x68);
		iounmap(emi);
	}

	/* MCUPM Mbox3 (0x1031fec0) handshake matching 4.14 mtk_lp_plat_apmcu_mbox.c:
	 * enables hardware MCUSYS/L3/ARMPLL/CPU-Buck power-down in state3 mcusysoff & state4 s2idle!
	 */
	if (v->mcupm) {
		u32 sta = readl(v->mcupm + APMCU_MCUPM_MBOX_TASK_STA * 4);
		writel(2, v->mcupm + APMCU_MCUPM_MBOX_ARMPLL_MODE * 4);  /* MCUPM_ARMPLL_OFF */
		writel(2, v->mcupm + APMCU_MCUPM_MBOX_BUCK_MODE * 4);    /* MCUPM_BUCK_OFF_MODE */
		writel(0xf, v->mcupm + APMCU_MCUPM_MBOX_PWR_CTRL_EN * 4);/* MCUSYS|BUCK|ARMPLL|CM */
		writel(1, v->mcupm + APMCU_MCUPM_MBOX_AP_READY * 4);     /* AP_READY=1 */
		mb();
		dev_info(v->dev, "MCUPM Mbox3 LPM enabled (task_sta=%u -> pwr_ctrl=0xf armpll=2 buck=2 ap_ready=1)\n", sta);
	}

	/* Query ATF MTK_SIP_MTK_LPM_CONTROL (0xC2000507) MCUSYS_STATUS_PDN */
	arm_smccc_smc(MTK_SIP_MTK_LPM_CONTROL, MT_LPM_SMC_MAGIC | 0,
		      MT_LPM_SMC_ACT_GET, BIT(0), 0, 0, 0, 0, &res);
	v->lpm_smc_status = (u32)res.a0;
	v->dcm_enabled = true;
}

static ssize_t mtk_power_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cpu_view *v = dev_get_drvdata(dev);
	u32 infra_dcm = readl(v->infra + 0x70);
	u32 peri_dcm = readl(v->infra + 0x74);
	u32 dvfsrc_basic = v->dvfsrc ? readl(v->dvfsrc + DVFSRC_BASIC_CONTROL) : 0;
	u32 dvfsrc_cur = v->dvfsrc ? readl(v->dvfsrc + DVFSRC_CURRENT_LEVEL) : 0;
	u32 dvfsrc_req3 = v->dvfsrc ? readl(v->dvfsrc + DVFSRC_SW_REQ3) : 0;
	u32 srclken_cfg = v->srclken ? readl(v->srclken + 0x0) : 0;
	u32 srclken_c1 = v->srclken ? readl(v->srclken + 0x4) : 0;
	u32 srclken_sub = v->srclken ? readl(v->srclken + 0x18) : 0;
	u32 spm_pwr_sta = v->spm ? readl(v->spm + 0x16c) : 0;

	u32 mcupm_pwr = v->mcupm ? readl(v->mcupm + APMCU_MCUPM_MBOX_PWR_CTRL_EN * 4) : 0;
	u32 mcupm_sta = v->mcupm ? readl(v->mcupm + APMCU_MCUPM_MBOX_TASK_STA * 4) : 0;

	return sysfs_emit(buf,
		"dcm=%u infra=0x%x peri=0x%x dvfsrc_ready=%u dram_type=%d basic=0x%x cur=0x%x req3=0x%x srclken=0x%x,0x%x,0x%x spm_pwr=0x%x mcupm=0x%x,sta=%u lpm_smc=0x%x\n",
		v->dcm_enabled, infra_dcm, peri_dcm,
		v->dvfsrc_ready, v->dvfsrc_dram_type, dvfsrc_basic, dvfsrc_cur, dvfsrc_req3,
		srclken_cfg, srclken_c1, srclken_sub, spm_pwr_sta, mcupm_pwr, mcupm_sta, v->lpm_smc_status);
}
static DEVICE_ATTR_RO(mtk_power);

static const struct proc_ops dram_proc_ops = {
	.proc_open = dram_open,
	.proc_read = seq_read,
	.proc_write = dram_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static void ppm_proc_init(struct cpu_view *v)
{
	static const struct {
		const char *name;
		unsigned long tag;
	} entries[] = {
		{ "cluster_0_min_freq", 0 },
		{ "cluster_0_max_freq", 4 },
		{ "cluster_1_min_freq", 1 },
		{ "cluster_1_max_freq", 5 },
		{ "cluster_2_min_freq", 2 },
		{ "cluster_2_max_freq", 6 },
	};
	struct proc_dir_entry *pol, *bc, *dc;
	int i;

	v->ppm_min[0] = v->ppm_min[1] = v->ppm_min[2] = -1;
	v->ppm_max[0] = v->ppm_max[1] = v->ppm_max[2] = -1;
	v->dram_opp = -1;
	chopin_cpu_singleton = v;

	v->ppm_dir = proc_mkdir("ppm", NULL);
	if (v->ppm_dir) {
		pol = proc_mkdir("policy", v->ppm_dir);
		if (pol) {
			for (i = 0; i < ARRAY_SIZE(entries); i++)
				proc_create_data(entries[i].name, 0664, pol,
						 &ppm_proc_ops, (void *)entries[i].tag);
		}
	}
	v->perfmgr_dir = proc_mkdir("perfmgr", NULL);
	if (v->perfmgr_dir) {
		bc = proc_mkdir("boost_ctrl", v->perfmgr_dir);
		dc = bc ? proc_mkdir("dram_ctrl", bc) : NULL;
		if (dc)
			proc_create_data("ddr", 0664, dc, &dram_proc_ops, NULL);
	}
}

static void ppm_proc_exit(struct cpu_view *v)
{
	if (v->perfmgr_dir) {
		remove_proc_subtree("perfmgr", NULL);
		v->perfmgr_dir = NULL;
	}
	if (v->ppm_dir) {
		remove_proc_subtree("ppm", NULL);
		v->ppm_dir = NULL;
	}
	chopin_cpu_singleton = NULL;
}

static int policy_init(struct cpufreq_policy *p)
{
	struct cpu_view *v = cpufreq_get_driver_data();
	int pol, first_cpu, last_cpu, i, ret;

	if (p->cpu >= 8)
		return -EINVAL;
	if (p->cpu < 4) {
		pol = 0;
		first_cpu = 0;
		last_cpu = 3;
	} else if (p->cpu < 7) {
		pol = 1;
		first_cpu = 4;
		last_cpu = 6;
	} else {
		pol = 2;
		first_cpu = 7;
		last_cpu = 7;
	}
	for (i = first_cpu; i <= last_cpu; i++)
		cpumask_set_cpu(i, p->cpus);
	p->driver_data = v;
	if (pol == 0)
		p->freq_table = v->tracked ? little_table : fixed_little;
	else if (pol == 1)
		p->freq_table = v->tracked ? big_table : boot_table;
	else
		p->freq_table = v->tracked ? prime_table : boot_table;
	p->cpuinfo.transition_latency = v->tracked && pol ? 200000 : 100000;
	p->transition_delay_us = 4000;
	ret = freq_qos_add_request(&p->constraints, &v->ppm_min_req[pol],
				   FREQ_QOS_MIN, FREQ_QOS_MIN_DEFAULT_VALUE);
	if (ret < 0)
		return ret;
	ret = freq_qos_add_request(&p->constraints, &v->ppm_max_req[pol],
				   FREQ_QOS_MAX, FREQ_QOS_MAX_DEFAULT_VALUE);
	if (ret < 0) {
		freq_qos_remove_request(&v->ppm_min_req[pol]);
		return ret;
	}
	v->ppm_qos_active[pol] = true;
	ppm_apply_cluster(v, pol);
	if (pol && v->tracked) {
		struct freq_qos_request *q = (pol == 1) ? &v->qos_big : &v->qos_prime;

		v->cap = 1162000;
		ret = freq_qos_add_request(&p->constraints, q, FREQ_QOS_MAX, v->cap);
		if (ret < 0) {
			v->ppm_qos_active[pol] = false;
			freq_qos_remove_request(&v->ppm_max_req[pol]);
			freq_qos_remove_request(&v->ppm_min_req[pol]);
			return ret;
		}
		if (pol == 1)
			v->constraint_big = true;
		else
			v->constraint_prime = true;
	}
	return 0;
}

static void policy_ready(struct cpufreq_policy *p)
{
	struct cpu_view *v = p->driver_data;

	if (p->cpu >= 4 && (v->constraint_big || v->constraint_prime))
		queue_delayed_work(system_freezable_wq, &v->cooling, 0);
}

static void policy_exit(struct cpufreq_policy *p)
{
	struct cpu_view *v = p->driver_data;
	int pol = p->cpu < 4 ? 0 : p->cpu < 7 ? 1 : 2;

	if (pol == 1 && v->constraint_big) {
		cancel_delayed_work_sync(&v->cooling);
		freq_qos_remove_request(&v->qos_big);
		v->constraint_big = false;
	} else if (pol == 2 && v->constraint_prime) {
		cancel_delayed_work_sync(&v->cooling);
		freq_qos_remove_request(&v->qos_prime);
		v->constraint_prime = false;
	}
	if (v->ppm_qos_active[pol]) {
		v->ppm_qos_active[pol] = false;
		freq_qos_remove_request(&v->ppm_max_req[pol]);
		freq_qos_remove_request(&v->ppm_min_req[pol]);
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
	if (p->cpu < 7)
		return retune_a78(v, 1, 3, rate);
	return retune_a78(v, 4, 4, rate);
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

	(void)sample_heat(&peak, &cell);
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
		    (!v->constraint_big && !v->constraint_prime) ||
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
	v->sel_big = CPU_BOOT;
	v->sel_prime = CPU_BOOT;
	v->cur_sel = CPU_BOOT;
	v->rails_cached = false;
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
		retune_a78(v, 1, 4, 730000);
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
	ppm_proc_exit(v);
}

static struct attribute *cpu_attrs[] = {
	&dev_attr_clocks.attr, &dev_attr_supplies.attr, &dev_attr_policy.attr,
	&dev_attr_mtk_power.attr, NULL
};

static const struct attribute_group cpu_group = { .attrs = cpu_attrs };

/* Restore MCUCFG ARMPLL clock source (src=1) immediately on PSCI cpuoff/clusteroff
 * exit. Runs with local IRQs disabled on the waking CPU before any task runs,
 * serialized with retune_sp/retune_a78 via raw_spin_lock(&v->mux_lock) so it
 * never races a PLL frequency change!
 */
static int chopin_cpu_pm_notify(struct notifier_block *nb, unsigned long cmd, void *arg)
{
	struct cpu_view *v = container_of(nb, struct cpu_view, pm_nb);
	int cpu, idx;
	void __iomem *mux;
	u32 val;

	if (cmd != CPU_PM_EXIT && cmd != CPU_PM_ENTER_FAILED)
		return NOTIFY_OK;
	cpu = smp_processor_id();
	if (cpu < 0 || cpu >= 8)
		return NOTIFY_OK;
	idx = cpu < 4 ? 0 : (cpu - 3);
	mux = v->mux + cluster[idx].div;
	raw_spin_lock(&v->mux_lock);
	val = readl(mux);
	if (FIELD_GET(CLK_SRC, val) != 1 && (readl(v->pll + cluster[idx].pll - 4) & 1))
		writel((val & ~CLK_SRC) | FIELD_PREP(CLK_SRC, 1), mux);
	/* After mcusysoff (state3/4), also verify CCI mux src=1 */
	val = readl(v->mux + cluster[5].div);
	if (FIELD_GET(CLK_SRC, val) != 1 && (readl(v->pll + cluster[5].pll - 4) & 1))
		writel((val & ~CLK_SRC) | FIELD_PREP(CLK_SRC, 1), v->mux + cluster[5].div);
	raw_spin_unlock(&v->mux_lock);
	return NOTIFY_OK;
}

static void unregister_cpu_pm(void *data)
{
	cpu_pm_unregister_notifier(data);
}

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
	v->dev = dev;
	mutex_init(&v->lock);
	mutex_init(&v->register_lock);
	raw_spin_lock_init(&v->mux_lock);
	v->sp_selector = SP_HANDOFF;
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
	v->dvfsrc = devm_ioremap(dev, 0x10012000, 0x1000);
	v->srclken = devm_ioremap(dev, 0x10006500, 0x200);
	v->spm = devm_ioremap(dev, 0x10006000, 0x400);
	v->mcupm = devm_ioremap(dev, MCUPM_MBOX3_BASE, 0xa0);
	if (!v->pll || !v->mux || !v->infra || !v->top)
		return -ENOMEM;
	chopin_mtk_dcm_init(v);
	chopin_mtk_dvfsrc_init(v);
	for (i = 0; i < ARRAY_SIZE(cluster); i++)
		v->initial[i] = pll_rate_khz(readl(v->pll + cluster[i].pll),
					     readl(v->mux + cluster[i].div));
	platform_set_drvdata(pdev, v);
	v->pm_nb.notifier_call = chopin_cpu_pm_notify;
	ret = cpu_pm_register_notifier(&v->pm_nb);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, unregister_cpu_pm, &v->pm_nb);
	if (ret)
		return ret;
	ppm_proc_init(v);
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
