// SPDX-License-Identifier: GPL-2.0-only
/* MT6891Z/CZA. Confirm the boot rails before allowing a clock change. */
#include <linux/arm-smccc.h>
#include <linux/bitfield.h>
#include <linux/capability.h>
#include <linux/cpu.h>
#include <linux/cpu_pm.h>
#include <linux/cpufreq.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/energy_model.h>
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
#include <linux/regulator/driver.h>
#include <linux/regulator/mt6315-regulator.h>
#include <linux/sched.h>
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
#define SP_BOOT_SRAM (SRAM_ZERO + 80)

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
	struct mutex qos_lock;
	raw_spinlock_t mux_lock;
	struct device *dev;
	void __iomem *pll, *mux, *top, *infra, *pmif;
	void __iomem *mp_cpusys, *dvfsrc, *srclken, *mcupm, *spm;
	bool dvfsrc_ready;
	int dvfsrc_dram_type;
	bool dcm_enabled;
	u32 lpm_smc_status;
	u8 vmd1_vosel[3];
	u32 vrfdig_vosel;
	bool vmd1_recorded;
	u32 initial[ARRAY_SIZE(cluster)];
	unsigned int reads;
	bool fault;
	bool registered, stopping;
	u32 transitions, errors, retries;
	struct regmap *pmic;
	u32 pmic_hwcid;
	struct cpufreq_driver driver;
	struct regulator *sram, *sram2;
	unsigned int power_steps, max_selector, rail_checks;
	unsigned int sp_selector, cur_sel, sel_big, sel_prime;
	u8 opp_idx[3], cci_mode;
	struct proc_dir_entry *cpufreq_dir;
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
	struct delayed_work idle_work;
	struct delayed_work boot_reg;
	u64 idle_us[4], wall_us[4];
	struct notifier_block pm_nb;
	unsigned int cap, ceiling;
	int peak, cell;
};

static struct cpu_view *chopin_cpu_singleton;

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
/* MT6315 W1S/W1C aliases from the shipping PMIC register map. */
#define MT6315_BUCK_TOP_CON0_SET	0x1441
#define MT6315_BUCK_TOP_CON0_CLR	0x1442
#define MT6315_S3			3
#define MT6315_S3_VBUCK1_ELR0		0x1449
#define MT6315_S3_VBUCK3_ELR4		0x144d
#define MT6315_S3_VBUCK4_ELR6		0x144f
#define MT6315_S3_VBUCK1_DBG0		0x1499
#define MT6315_S3_VBUCK3_DBG0		0x1599
#define MT6315_S3_VBUCK4_DBG0		0x1619
#define MT6359P_BUCK_VPU_ELR0		0x14ac

static int read_buck(struct cpu_view *v, u8 sid, u16 reg, u8 *value)
{
	u32 st;
	int rc;

	if (v->fault || (sid != 3 && sid != 6 && sid != 7))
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

static int write_buck(struct cpu_view *v, u8 sid, u16 reg, u8 value)
{
	u32 st;
	int rc;

	lockdep_assert_held(&v->lock);
	if (v->fault)
		return -EIO;
	if (FIELD_GET(PMIF_STATE, readl(v->pmif + 0xca8)))
		return -EBUSY;
	writel(value, v->pmif + 0xc84);
	writel(3U << 30 | BIT(29) | (u32)sid << 24 | reg, v->pmif + 0xc80);
	udelay(2);
	rc = readl_poll_timeout_atomic(v->pmif + 0xca8, st, !FIELD_GET(PMIF_STATE, st),
				       1, 1000);
	if (rc)
		v->fault = true;
	return rc;
}

static void chopin_vmd1_dump_pmic_regs(struct cpu_view *v, const char *tag)
{
	unsigned int r_spar = 0, r_cw00 = 0, r_cw09 = 0, r_vpu = 0;
	unsigned int r_vrf18 = 0, r_vrf12c = 0, r_vrf12m = 0;
	unsigned int r_vrfckm = 0, r_vrfcko = 0, r_vbbckm = 0, r_vbbcko = 0;

	if (!v || !v->pmic)
		return;
	regmap_read(v->pmic, 0x05b8, &r_spar);
	regmap_read(v->pmic, 0x0788, &r_cw00);
	regmap_read(v->pmic, 0x079e, &r_cw09);
	regmap_read(v->pmic, 0x14ac, &r_vpu);
	regmap_read(v->pmic, 0x1bb0, &r_vrf18);
	regmap_read(v->pmic, 0x1bc0, &r_vrf12c);
	regmap_read(v->pmic, 0x1bc2, &r_vrf12m);
	regmap_read(v->pmic, 0x1d20, &r_vrfckm);
	regmap_read(v->pmic, 0x1d22, &r_vrfcko);
	regmap_read(v->pmic, 0x1d32, &r_vbbckm);
	regmap_read(v->pmic, 0x1d34, &r_vbbcko);
	dev_info(v->dev,
		 "MD1 PMIC[%s]: spar=%04x cw00=%04x cw09=%04x vpu=%04x vrf18=%04x vrf12=%04x/%04x vrfck=%04x/%04x vbbck=%04x/%04x\n",
		 tag, r_spar, r_cw00, r_cw09, r_vpu, r_vrf18,
		 r_vrf12c, r_vrf12m, r_vrfckm, r_vrfcko, r_vbbckm, r_vbbcko);
}

static void chopin_vmd1_pmic_record(struct cpu_view *v)
{
	u32 vpu = 0;
	int vpu_rc;

	guard(mutex)(&v->lock);
	if (v->vmd1_recorded)
		return;
	if (read_buck(v, MT6315_S3, MT6315_S3_VBUCK1_DBG0, &v->vmd1_vosel[0]) ||
	    read_buck(v, MT6315_S3, MT6315_S3_VBUCK3_DBG0, &v->vmd1_vosel[1]) ||
	    read_buck(v, MT6315_S3, MT6315_S3_VBUCK4_DBG0, &v->vmd1_vosel[2])) {
		dev_warn(v->dev, "failed to record MT6315 S3 MD1 default VOSELs\n");
		return;
	}
	vpu_rc = regmap_read(v->pmic, MT6359P_BUCK_VPU_ELR0, &vpu);
	if (vpu_rc) {
		dev_warn(v->dev, "failed to record MT6359P VRFDIG VOSEL (%d)\n", vpu_rc);
		return;
	}
	v->vrfdig_vosel = vpu & 0x7f;
	v->vmd1_recorded = true;
	dev_info(v->dev,
		 "recorded MD1 PMIC defaults: vmodem=0x%02x vnr=0x%02x vsram_md=0x%02x vrfdig=0x%02x\n",
		 v->vmd1_vosel[0], v->vmd1_vosel[1], v->vmd1_vosel[2], v->vrfdig_vosel);
	chopin_vmd1_dump_pmic_regs(v, "record");
}

void chopin_vmd1_pmic_restore(void);
void chopin_vmd1_pmic_restore(void)
{
	struct cpu_view *v = READ_ONCE(chopin_cpu_singleton);
	int rc = 0;

	if (!v)
		return;
	if (!v->vmd1_recorded) {
		chopin_vmd1_pmic_record(v);
		return;
	}
	guard(mutex)(&v->lock);
	if (v->vmd1_vosel[0])
		rc |= write_buck(v, MT6315_S3, MT6315_S3_VBUCK1_ELR0, v->vmd1_vosel[0]);
	if (v->vmd1_vosel[1])
		rc |= write_buck(v, MT6315_S3, MT6315_S3_VBUCK3_ELR4, v->vmd1_vosel[1]);
	if (v->vmd1_vosel[2])
		rc |= write_buck(v, MT6315_S3, MT6315_S3_VBUCK4_ELR6, v->vmd1_vosel[2]);
	if (v->vrfdig_vosel)
		rc |= regmap_update_bits(v->pmic, MT6359P_BUCK_VPU_ELR0, 0x7f, v->vrfdig_vosel);
	if (rc)
		dev_err(v->dev, "MD1 PMIC restore error (rc=%d): vmodem=0x%02x vnr=0x%02x vsram_md=0x%02x vrfdig=0x%02x\n",
			rc, v->vmd1_vosel[0], v->vmd1_vosel[1], v->vmd1_vosel[2], v->vrfdig_vosel);
	else
		dev_info(v->dev,
			 "restored MD1 PMIC defaults: vmodem=0x%02x vnr=0x%02x vsram_md=0x%02x vrfdig=0x%02x\n",
			 v->vmd1_vosel[0], v->vmd1_vosel[1], v->vmd1_vosel[2], v->vrfdig_vosel);
	chopin_vmd1_dump_pmic_regs(v, "restore");
}
EXPORT_SYMBOL_GPL(chopin_vmd1_pmic_restore);

bool chopin_md_crystal_present(void);
bool chopin_md_crystal_present(void)
{
	struct cpu_view *v = READ_ONCE(chopin_cpu_singleton);
	unsigned int val = 0;

	if (!v || !v->pmic || regmap_read(v->pmic, 0x05b8, &val)) {
		pr_err("chopin-cpu: MD1 RTC SPAR0 unavailable, assuming crystal\n");
		return true;
	}
	pr_info("chopin-cpu: MD1 RTC SPAR0=0x%04x crystal=%d\n", val, !!(val & BIT(6)));
	return !!(val & BIT(6));
}
EXPORT_SYMBOL_GPL(chopin_md_crystal_present);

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

static int read_sram_rail(struct cpu_view *v, bool sp, u32 *sel, u32 *val)
{
	u32 elr = sp ? MT6359P_LDO_VSRAM_PROC2_ELR : MT6359P_LDO_VSRAM_PROC1_ELR;
	u32 mon = sp ? MT6359P_LDO_VSRAM_PROC2_VOSEL1 : MT6359P_LDO_VSRAM_PROC1_VOSEL1;

	if (regmap_read(v->pmic, elr, sel) || regmap_read(v->pmic, mon, val))
		return -EIO;
	*sel &= 0x7f;
	*val = (*val >> 8) & 0x7f;
	return 0;
}

static ssize_t supplies_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cpu_view *v = dev_get_drvdata(dev);
	u32 sel1, val1, sel2, val2;
	u32 gate, top, init, inf, arb, enabled;
	int n = 0;

	guard(mutex)(&v->lock);
	if (!read_sram_rail(v, false, &sel1, &val1) &&
	    !read_sram_rail(v, true, &sel2, &val2)) {
		n += sysfs_emit_at(buf, n, "sram1 selector=%u monitor=%u\n", sel1, val1);
		n += sysfs_emit_at(buf, n, "sram2 selector=%u monitor=%u\n", sel2, val2);
	} else {
		n += sysfs_emit_at(buf, n, "sram unavailable\n");
	}
	n += sysfs_emit_at(buf, n, "pmic=%04x\n", v->pmic_hwcid);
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

/* MT6893 26G26G EEM on this unit. CPU tables ascend and include
 * one 6.25 mV step of margin, limited to the measured ceilings.
 */
#define OPP(mhz, sel) { .frequency = (mhz) * 1000, .driver_data = (sel) }
static struct cpufreq_frequency_table little_table[] = {
	OPP(500, 89), OPP(600, 90), OPP(675, 92), OPP(750, 94),
	OPP(850, 97), OPP(925, 99), OPP(1000, 101), OPP(1075, 103),
	OPP(1250, 107), OPP(1350, 110), OPP(1450, 112), OPP(1525, 114),
	OPP(1625, 117), OPP(1725, 122), OPP(1800, 124), OPP(2000, 132),
	{ .frequency = CPUFREQ_TABLE_END },
};

static struct cpufreq_frequency_table fixed_little[] = {
	OPP(1791, 124), { .frequency = CPUFREQ_TABLE_END },
};

static struct cpufreq_frequency_table boot_table[] = {
	OPP(730, 104), OPP(902, 104), OPP(1046, 104), OPP(1162, 104),
	{ .frequency = CPUFREQ_TABLE_END },
};

static struct cpufreq_frequency_table big_table[] = {
	OPP(437, 90), OPP(700, 90), OPP(902, 94), OPP(1046, 97),
	OPP(1162, 99), OPP(1335, 103), OPP(1451, 105), OPP(1537, 107),
	OPP(1624, 108), OPP(1740, 110), OPP(1855, 115), OPP(1985, 120),
	OPP(2200, 128), OPP(2354, 134), OPP(2507, 140), OPP(2600, 142),
	{ .frequency = CPUFREQ_TABLE_END },
};

static struct cpufreq_frequency_table prime_table[] = {
	OPP(659, 90), OPP(921, 95), OPP(1108, 98), OPP(1258, 101),
	OPP(1370, 103), OPP(1482, 105), OPP(1632, 107), OPP(1745, 109),
	OPP(1820, 110), OPP(1938, 115), OPP(2032, 120), OPP(2127, 124),
	OPP(2292, 131), OPP(2410, 136), OPP(2529, 141), OPP(2600, 142),
	{ .frequency = CPUFREQ_TABLE_END },
};

/* Firmware indices descend from fastest (0) to slowest (15). */
static const struct cpufreq_frequency_table cci_table[] = {
	OPP(1700, 136), OPP(1540, 133), OPP(1400, 131), OPP(1322, 126),
	OPP(1288, 122), OPP(1255, 119), OPP(1182, 114), OPP(1092, 111),
	OPP(1021, 109), OPP(949, 106), OPP(895, 104), OPP(824, 101),
	OPP(770, 99), OPP(716, 97), OPP(627, 94), OPP(520, 89),
};

/* Stock mtk_cpufreq_opp_pv_table.h CCI_26G26G[mode][min(L,B)][LL]. */
static const u8 cci_map[2][16][16] = {
	{ /* Normal */
		{  4,  5,  6,  6,  7,  8,  8,  8,  8,  8,  8,  8,  8,  8,  8,  8 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 10, 10, 10, 10, 10, 10, 10 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 10, 10, 10, 10, 10, 10, 10 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 11, 11, 11, 11, 11, 11 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 12, 12, 12, 12, 12, 12 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 13, 13, 13, 13, 13, 13 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 13, 13, 13, 13, 13, 13 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 13, 13, 14, 14, 14, 14 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 13, 13, 14, 15, 15, 15 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 13, 13, 14, 15, 15, 15 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 13, 13, 14, 15, 15, 15 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 13, 13, 14, 15, 15, 15 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 13, 13, 14, 15, 15, 15 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 13, 13, 14, 15, 15, 15 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 13, 13, 14, 15, 15, 15 },
		{  4,  5,  6,  6,  7,  8,  9, 10, 10, 11, 13, 13, 14, 15, 15, 15 },
	},
	{ /* Perf */
		{  0,  0,  0,  1,  1,  2,  2,  2,  2,  2,  2,  2,  2,  2,  2,  2 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  5,  5,  5,  5,  5,  5,  5 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  6,  6,  6,  6,  6,  6 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  6,  6,  6,  6,  6,  6 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  7,  7,  7,  7,  7,  7 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  8,  8,  8,  8,  8,  8 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  8,  9,  9,  9,  9,  9 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  8,  9, 10, 10, 10, 10 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  8,  9, 10, 12, 12, 12 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  8,  9, 10, 12, 13, 13 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  8,  9, 10, 12, 14, 14 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  8,  9, 10, 12, 14, 14 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  8,  9, 10, 12, 14, 15 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  8,  9, 10, 12, 14, 15 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  8,  9, 10, 12, 14, 15 },
		{  0,  0,  0,  1,  1,  2,  3,  4,  5,  6,  8,  9, 10, 12, 14, 15 },
	},
};

static u32 domain_rate(struct cpu_view *v, int id)
{
	u32 pll = readl(v->pll + cluster[id].pll);
	u32 mux = readl(v->mux + cluster[id].div);

	if (FIELD_GET(CLK_DIV, mux) != 8)
		return 0;
	return DIV_ROUND_CLOSEST(pll_rate_khz(pll, mux), 1000) * 1000;
}

/* Read both the programmed selectors and the physical monitors on every
 * move. Only the original SP handoff has less than the runtime margin.
 */
static int feedback(struct cpu_view *v, bool sp, struct chopin_rails *actual)
{
	u32 sram_sel, sram_val;
	u8 sid = sp ? MT6315_SP : MT6315_PP;
	u8 sel, val, enabled;

	lockdep_assert_held(&v->lock);
	if (v->fault || (readl(v->infra + 0x90) & 3) || (readl(v->top + 0x110) & BIT(7)) ||
	    !(readl(v->pmif) & 1) || !(readl(v->pmif + 0x24) & BIT(6)) ||
	    !(readl(v->pmif + 0x150) & BIT(6)) || !(readl(v->pmif + 0x3b4) & 1))
		return -EIO;
	if (read_sram_rail(v, sp, &sram_sel, &sram_val) || sram_sel != sram_val)
		return -ERANGE;
	if (read_buck(v, sid, sp ? MT6315_BUCK_TOP_ELR4 : MT6315_BUCK_TOP_ELR0, &sel) ||
	    read_buck(v, sid, sp ? MT6315_VBUCK3_DBG0 : MT6315_VBUCK1_DBG0, &val) ||
	    read_buck(v, sid, sp ? MT6315_VBUCK3_DBG4 : MT6315_VBUCK1_DBG4, &enabled))
		return -EIO;
	actual->cpu = val;
	actual->sram = sram_val + SRAM_ZERO;
	if (val != sel || !(enabled & 1))
		return -ERANGE;
	if (sp && val > CPU_CEILING) {
		if (val > SP_HANDOFF || actual->sram != SP_BOOT_SRAM ||
		    domain_rate(v, 0) != 1791000 || domain_rate(v, 5) != 800000)
			return -ERANGE;
	} else if (!valid_rails(*actual) ||
		   actual->sram > (sp ? SP_BOOT_SRAM : CPU_CEILING + SRAM_MARGIN)) {
		return -ERANGE;
	}
	v->rail_checks++;
	return 0;
}

static int set_sram(struct cpu_view *v, bool sp, int sel)
{
	struct regulator *reg = sp ? v->sram2 : v->sram;
	int uv = sel * CPU_UV_STEP;

	if (reg)
		return regulator_set_voltage(reg, uv, uv);
	/* cpu.dtso only exposes PROC1. On MT6359P PROC2 ELR[6:0] is
	 * writable, VOSEL1[14:8] is the independent DA monitor.
	 */
	if (!sp)
		return -ENODEV;
	return regmap_update_bits(v->pmic, MT6359P_LDO_VSRAM_PROC2_ELR,
				  GENMASK(6, 0), sel - SRAM_ZERO);
}

/* With both boot clocks restored, bridge the bootloader's equal 1 V
 * selectors and the runtime envelope. SRAM2 stays at 1 V throughout
 * the exceptional portion. No runtime OPP can request this voltage.
 */
static int next_sp_boot(struct chopin_rails *r, bool restore)
{
	if (!restore) {
		r->cpu = max(CPU_CEILING, r->cpu - MAX_MOVE);
		return 1;
	}
	if (r->cpu < CPU_CEILING)
		return next_rail(r, CPU_CEILING);
	if (r->sram != SP_BOOT_SRAM)
		r->sram = SP_BOOT_SRAM;
	else if (r->cpu < SP_HANDOFF)
		r->cpu = min(SP_HANDOFF, round_up(r->cpu + 1, MAX_MOVE));
	else
		return 0;
	return 1;
}

static int track_rails(struct cpu_view *v, bool sp, int target)
{
	struct chopin_rails actual, next;
	bool restore = sp && target == SP_HANDOFF;
	int i, ret;

	lockdep_assert_held(&v->lock);
	if (restore && (domain_rate(v, 0) != 1791000 || domain_rate(v, 5) != 800000))
		return -EINVAL;
	ret = feedback(v, sp, &actual);
	if (ret)
		goto fault;
	if (actual.cpu != (sp ? v->sp_selector : v->cur_sel))
		goto mismatch;
	for (i = 0; i < RAIL_STEPS; i++) {
		next = actual;
		if (restore || (sp && actual.cpu > CPU_CEILING))
			ret = next_sp_boot(&next, restore);
		else
			ret = next_rail(&next, target);
		if (!ret)
			return 0;
		if (ret < 0 || !v->tracked || abs(next.cpu - actual.cpu) > MAX_MOVE ||
		    abs(next.sram - actual.sram) > MAX_MOVE)
			goto mismatch;
		if (next.sram != actual.sram)
			ret = set_sram(v, sp, next.sram);
		else
			ret = write_buck(v, sp ? MT6315_SP : MT6315_PP,
					 sp ? MT6315_BUCK_TOP_ELR4 : MT6315_BUCK_TOP_ELR0,
					 next.cpu);
		if (ret)
			goto fault;
		udelay(15);
		ret = feedback(v, sp, &actual);
		if (ret)
			goto fault;
		if (actual.cpu != next.cpu || actual.sram != next.sram)
			goto mismatch;
		if (sp) {
			v->sp_selector = actual.cpu;
		} else {
			v->cur_sel = actual.cpu;
			v->max_selector = max(v->max_selector, v->cur_sel);
		}
		v->power_steps++;
	}
	ret = -ETIMEDOUT;
	goto fault;
mismatch:
	ret = -ERANGE;
fault:
	/* Never lower a second rail or raise a clock after ambiguous feedback. */
	v->fault = true;
	return ret;
}

/* The A55 domain and DSU have independent single PLLs and the same
 * glitch-free 26 MHz intermediate as the four A78 PLLs. No voltage or
 * MCUCFG divider changes in this path.
 */
static int retune_sp(struct cpu_view *v, unsigned int id, unsigned int khz)
{
	struct cpufreq_frequency_table *opp;
	int i;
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
	} else if (id != 5) {
		return -EINVAL;
	} else if (khz != 800000) {
		for (i = 0; i < ARRAY_SIZE(cci_table); i++)
			if (cci_table[i].frequency == khz)
				break;
		if (i == ARRAY_SIZE(cci_table))
			return -EINVAL;
	}
	old = domain_rate(v, id);
	if (!old)
		return -EIO;
	if (old == khz)
		return 0;
	if (khz > old && (v->fault || v->errors)) {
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
 * sharing VBUCK1/VSRAM1 at max(sel_big, sel_prime).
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
	new_big = (first == 1) ? target_sel : v->sel_big;
	new_prime = (last == 4) ? target_sel : v->sel_prime;
	need_rail = max(new_big, new_prime);
	if (need_rail > v->cur_sel) {
		ret = track_rails(v, false, need_rail);
		if (ret)
			return ret;
	}
	if (khz == old)
		goto settled;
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
	v->transitions++;
settled:
	v->sel_big = new_big;
	v->sel_prime = new_prime;
	if (need_rail < v->cur_sel && v->tracked && !v->fault) {
		ret = track_rails(v, false, need_rail);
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
	/* Match stock 4.14 in-kernel mtk_cl_ctm (Target Tj = 95 C, Exit Tj = 85 C):
	 * 100% unthrottled 2.6 GHz below 95 C; smooth proportional OPP step-down at
	 * 95..111 C so sustained 8-core loads never trip the 117 C hardware LVTS
	 * power-off while Android ThermalHAL has no direct LVTS cooling device.
	 */
	if (v->fault || v->errors) {
		cap = 730000;
	} else if (ret) {
		cap = prev;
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
	} else if (prev < v->ceiling && peak >= 85000) {
		cap = min(v->ceiling, prev + 250000);
	}
	mutex_unlock(&v->lock);
	if (cap != prev) {
		scoped_guard(mutex, &v->qos_lock) {
			if (v->constraint_big)
				freq_qos_update_request(&v->qos_big, cap);
			if (v->constraint_prime)
				freq_qos_update_request(&v->qos_prime, cap);
			WRITE_ONCE(v->cap, cap);
		}
	}
	queue_delayed_work(system_freezable_wq, &v->cooling,
			   msecs_to_jiffies(peak >= 85000 ? 100 :
				    (ret || peak >= 65000) ? 500 : 2000));
}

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
	scoped_guard(mutex, &v->qos_lock) {
		if (is_max)
			v->ppm_max[cl] = val;
		else
			v->ppm_min[cl] = val;
		ppm_apply_cluster(v, cl);
	}
	return count;
}

int chopin_cpu_set_cluster_max(int cluster, int max_khz);
int chopin_cpu_set_cluster_max(int cluster, int max_khz)
{
	struct cpu_view *v = READ_ONCE(chopin_cpu_singleton);

	if (!v)
		return -ENODEV;
	if (cluster < 0 || cluster > 2 || max_khz < -1)
		return -EINVAL;
	scoped_guard(mutex, &v->qos_lock) {
		v->ppm_max[cluster] = max_khz;
		ppm_apply_cluster(v, cluster);
	}
	return 0;
}
EXPORT_SYMBOL_GPL(chopin_cpu_set_cluster_max);

static const struct proc_ops ppm_proc_ops = {
	.proc_open = ppm_open,
	.proc_read = seq_read,
	.proc_write = ppm_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

/* MT6893 hardware DVFSRC (0x10012000) + SPM VCOREFS firmware handshake,
 * aligned 1:1 with stock 4.14 helio-dvfsrc-mt6893.c & helio-dvfsrc-smc-control.c:
 *   1. Kick SPM VCOREFS firmware via MTK_SIP_KERNEL_SPM_VCOREFS_ARGS (0xC2000226)
 *      (CMD_0 + CMD_1 with SPM_FLAG_RUN_COMMON_SCENARIO + CMD_3 PWRAP VCORE cmds 16..20)
 *      so SPM actively services DVFSRC requests from AP/GPU/MM/ISP and MD1 (Modem HRT).
 *   2. Program the exact MT6893 DVFSRC init register table including MD_HRT_BW_0..10,
 *      HRT1_REQ_MD_BW_0..10, 95MD_SCEN_BW0..4, DVFSRC_LEVEL_MASK=0x00CCCC80,
 *      DVFSRC_QOS_EN=0x407C, and DVFSRC_BASIC_CONTROL=0x66F8014B.
 *   3. Release the AP DVFSRC_SW_REQ3 vote at runtime idle while
 *      honouring PowerHAL /proc/perfmgr/boost_ctrl/dram_ctrl/ddr requests.
 */
#define MTK_SIP_KERNEL_SPM_VCOREFS_ARGS	0xC2000226UL
#define VCOREFS_SMC_CMD_0		0
#define VCOREFS_SMC_CMD_1		1
#define VCOREFS_SMC_CMD_3		3
#define VCOREFS_SMC_CMD_5		5
#define SPM_FLAG_RUN_COMMON_SCENARIO	BIT(10)

#define DVFSRC_BASIC_CONTROL		0x000
#define DVFSRC_SW_REQ3			0x00c
#define DVFSRC_BASIC_CONTROL_3		0x310
#define DVFSRC_LEVEL_MASK		0x318
#define DVFSRC_RSRV_4			0x610
#define DVFSRC_DEBUG_STA_0		0x700
#define DVFSRC_DEBUG_STA_3		0x70c
#define DVFSRC_CURRENT_LEVEL		0xd44
#define DVFSRC_TARGET_LEVEL		0xd48
#define DVFSRC_CURRENT_FORCE		0xd6c
#define DDR_SW_AP_SHIFT			12
#define DDR_SW_AP_MASK			0x7U
#define VCORE_SW_AP_SHIFT		4
#define VCORE_SW_AP_MASK		0x7U

#define SPM_SW_FLAG_0			0x600
#define SPM_DVFS_LEVEL			0x4a4

static const struct {
	u32 off;
	u32 val;
} mt6893_dvfsrc_init_table[] = {
	{ 0xA60, 0x0000001E }, /* DVFSRC_HRT_REQ_UNIT */
	{ 0x314, 0x00001965 }, /* DVFSRC_DEBOUNCE_TIME */
	{ 0x0F8, 0x0000001E }, /* DVFSRC_TIMEOUT_NEXTREQ */
	{ 0x318, 0x001DC000 }, /* DVFSRC_LEVEL_MASK */
	{ 0x318, 0x00CCCC80 }, /* DVFSRC_LEVEL_MASK (MT6893 final) */

	{ 0xA34, 0x00000033 }, /* DVFSRC_DDR_QOS0 */
	{ 0xA38, 0x0000004C }, /* DVFSRC_DDR_QOS1 */
	{ 0xA3C, 0x00000062 }, /* DVFSRC_DDR_QOS2 */
	{ 0xA40, 0x00000077 }, /* DVFSRC_DDR_QOS3 */
	{ 0xA44, 0x00000099 }, /* DVFSRC_DDR_QOS4 */
	{ 0xD18, 0x000000CC }, /* DVFSRC_DDR_QOS5 */
	{ 0xD1C, 0x000000EE }, /* DVFSRC_DDR_QOS6 */

	{ 0x100, 0x60547064 }, /* DVFSRC_LEVEL_LABEL_0_1 */
	{ 0x104, 0x50436053 }, /* DVFSRC_LEVEL_LABEL_2_3 */
	{ 0x108, 0x40335042 }, /* DVFSRC_LEVEL_LABEL_4_5 */
	{ 0x10C, 0x40314032 }, /* DVFSRC_LEVEL_LABEL_6_7 */
	{ 0x110, 0x30223023 }, /* DVFSRC_LEVEL_LABEL_8_9 */
	{ 0x114, 0x30203021 }, /* DVFSRC_LEVEL_LABEL_10_11 */
	{ 0x118, 0x20122013 }, /* DVFSRC_LEVEL_LABEL_12_13 */
	{ 0x11C, 0x20102011 }, /* DVFSRC_LEVEL_LABEL_14_15 */
	{ 0xD4C, 0x10021003 }, /* DVFSRC_LEVEL_LABEL_16_17 */
	{ 0xD50, 0x10001001 }, /* DVFSRC_LEVEL_LABEL_18_19 */
	{ 0xD54, 0x00120013 }, /* DVFSRC_LEVEL_LABEL_20_21 */
	{ 0xD58, 0x00100011 }, /* DVFSRC_LEVEL_LABEL_22_23 */

	{ 0x30C, 0x00000040 }, /* DVFSRC_MD_LATENCY_IMPROVE */
	{ 0xA64, 0x001AA1AA }, /* DVSFRC_HRT_REQ_MD_URG */
	{ 0xA68, 0x00200802 }, /* DVFSRC_HRT_REQ_MD_BW_0 */
	{ 0xA6C, 0x00200802 }, /* DVFSRC_HRT_REQ_MD_BW_1 */
	{ 0xA70, 0x00200800 }, /* DVFSRC_HRT_REQ_MD_BW_2 */
	{ 0xA74, 0x00400802 }, /* DVFSRC_HRT_REQ_MD_BW_3 */
	{ 0xA78, 0x00601404 }, /* DVFSRC_HRT_REQ_MD_BW_4 */
	{ 0xA7C, 0x00D02C09 }, /* DVFSRC_HRT_REQ_MD_BW_5 */
	{ 0xA80, 0x00000012 }, /* DVFSRC_HRT_REQ_MD_BW_6 */
	{ 0xA84, 0x00000024 }, /* DVFSRC_HRT_REQ_MD_BW_7 */
	{ 0xAA8, 0x00000000 }, /* DVFSRC_HRT_REQ_MD_BW_8 */
	{ 0xAAC, 0x00000000 }, /* DVFSRC_HRT_REQ_MD_BW_9 */
	{ 0xAB0, 0x0006A800 }, /* DVFSRC_HRT_REQ_MD_BW_10 */
	{ 0xA88, 0x04B12C4B }, /* DVFSRC_HRT1_REQ_MD_BW_0 */
	{ 0xA8C, 0x04B12C4B }, /* DVFSRC_HRT1_REQ_MD_BW_1 */
	{ 0xA90, 0x04B12C00 }, /* DVFSRC_HRT1_REQ_MD_BW_2 */
	{ 0xA94, 0x04B12C4B }, /* DVFSRC_HRT1_REQ_MD_BW_3 */
	{ 0xA98, 0x04B12C4B }, /* DVFSRC_HRT1_REQ_MD_BW_4 */
	{ 0xA9C, 0x04B12C4B }, /* DVFSRC_HRT1_REQ_MD_BW_5 */
	{ 0xAA0, 0x0000004B }, /* DVFSRC_HRT1_REQ_MD_BW_6 */
	{ 0xAA4, 0x0000005C }, /* DVFSRC_HRT1_REQ_MD_BW_7 */
	{ 0xAB4, 0x00000000 }, /* DVFSRC_HRT1_REQ_MD_BW_8 */
	{ 0xAB8, 0x00000000 }, /* DVFSRC_HRT1_REQ_MD_BW_9 */
	{ 0xABC, 0x0006A800 }, /* DVFSRC_HRT1_REQ_MD_BW_10 */

	{ 0x534, 0x40444440 }, /* DVFSRC_95MD_SCEN_BW0_T */
	{ 0x538, 0x43344444 }, /* DVFSRC_95MD_SCEN_BW1_T */
	{ 0x53C, 0x04300444 }, /* DVFSRC_95MD_SCEN_BW2_T */
	{ 0x540, 0x60000000 }, /* DVFSRC_95MD_SCEN_BW3_T */
	{ 0x524, 0x20222220 }, /* DVFSRC_95MD_SCEN_BW0 */
	{ 0x528, 0x22222222 }, /* DVFSRC_95MD_SCEN_BW1 */
	{ 0x52C, 0x02200222 }, /* DVFSRC_95MD_SCEN_BW2 */
	{ 0x530, 0x60000000 }, /* DVFSRC_95MD_SCEN_BW3 */
	{ 0x544, 0x00000006 }, /* DVFSRC_95MD_SCEN_BW4 */

	{ 0xA00, 0x00004321 }, /* DVFSRC_DDR_REQUEST */
	{ 0xA08, 0x00000765 }, /* DVFSRC_DDR_REQUEST3 */
	{ 0xAE0, 0x76543210 }, /* DVFSRC_DDR_ADD_REQUEST */
	{ 0xD74, 0x66543210 }, /* DVFSRC_EMI_ADD_REQUEST */
	{ 0xAC4, 0x77654321 }, /* DVFSRC_HRT_REQUEST */
	{ 0xA10, 0x54321000 }, /* DVFSRC_DDR_REQUEST5 */
	{ 0xA18, 0x76000000 }, /* DVFSRC_DDR_REQUEST7 */
	{ 0x308, 0x4C2D0000 }, /* DVFSRC_EMI_MON_DEBOUNCE_TIME */
	{ 0x078, 0x21110000 }, /* DVFSRC_VCORE_REQUEST4 */

	{ 0xD38, 0x3A543A54 }, /* DVFSRC_HRT_HIGH_3 */
	{ 0xAC8, 0x314C2306 }, /* DVFSRC_HRT_HIGH_2 */
	{ 0xACC, 0x1AD21700 }, /* DVFSRC_HRT_HIGH_1 */
	{ 0xAD0, 0x0E100960 }, /* DVFSRC_HRT_HIGH */
	{ 0xD3C, 0x3A533A53 }, /* DVFSRC_HRT_LOW_3 */
	{ 0xAD4, 0x314B2305 }, /* DVFSRC_HRT_LOW_2 */
	{ 0xAD8, 0x1AD116FF }, /* DVFSRC_HRT_LOW_1 */
	{ 0xADC, 0x0E0F095F }, /* DVFSRC_HRT_LOW */

	{ 0x0C8, 0x00000002 }, /* DVFSRC_INT_EN */
	{ 0x280, 0x0000407C }, /* DVFSRC_QOS_EN */

	{ 0xD6C, 0x00000004 }, /* DVFSRC_CURRENT_FORCE */
	{ 0x000, 0x66F8404B }, /* DVFSRC_BASIC_CONTROL */
	{ 0x000, 0x66F8014B }, /* DVFSRC_BASIC_CONTROL */
	{ 0xD6C, 0x00000000 }, /* DVFSRC_CURRENT_FORCE */
};

static void dvfsrc_apply_ddr(struct cpu_view *v, int opp);

static void chopin_mtk_dvfsrc_init(struct cpu_view *v)
{
	static const u8 pwrap_vcore[5] = { 0x38, 0x34, 0x28, 0x20, 0x1c };
	struct arm_smccc_res res = {};
	u32 rsrv;
	size_t i;

	if (!v || !v->dvfsrc)
		return;

	/* Program SPM PWRAP VCORE commands 16..20 (750/725/650/600/575 mV) */
	for (i = 0; i < ARRAY_SIZE(pwrap_vcore); i++)
		arm_smccc_smc(MTK_SIP_KERNEL_SPM_VCOREFS_ARGS,
			      VCOREFS_SMC_CMD_3, 16 + i, pwrap_vcore[i],
			      0, 0, 0, 0, &res);

	/* Start SPM VCOREFS firmware if not already running */
	memset(&res, 0, sizeof(res));
	arm_smccc_smc(MTK_SIP_KERNEL_SPM_VCOREFS_ARGS,
		      VCOREFS_SMC_CMD_5, 0, 0, 0, 0, 0, 0, &res);
	if (!res.a0) {
		arm_smccc_smc(MTK_SIP_KERNEL_SPM_VCOREFS_ARGS,
			      VCOREFS_SMC_CMD_0, 0, 0, 0, 0, 0, 0, &res);
		arm_smccc_smc(MTK_SIP_KERNEL_SPM_VCOREFS_ARGS,
			      VCOREFS_SMC_CMD_1, SPM_FLAG_RUN_COMMON_SCENARIO,
			      0, 0, 0, 0, 0, &res);
	}

	/* Program exact MT6893 DVFSRC table matching 4.14 helio-dvfsrc-mt6893.c */
	rsrv = readl(v->dvfsrc + DVFSRC_RSRV_4);
	writel(((rsrv >> 28) & 1) ? 0xE : 0x6, v->dvfsrc + DVFSRC_BASIC_CONTROL_3);
	for (i = 0; i < ARRAY_SIZE(mt6893_dvfsrc_init_table); i++)
		writel(mt6893_dvfsrc_init_table[i].val,
		       v->dvfsrc + mt6893_dvfsrc_init_table[i].off);

	v->dvfsrc_dram_type = 3; /* LPDDR4X */
	v->dvfsrc_ready = true;
	dvfsrc_apply_ddr(v, -1);
	dev_info(v->dev,
		 "MT6893 DVFSRC+SPMFW aligned to 4.14 (basic=0x%x cur=0x%x mask=0x%x spm_sw0=0x%x spm_dvfs=0x%x)\n",
		 readl(v->dvfsrc + DVFSRC_BASIC_CONTROL),
		 readl(v->dvfsrc + DVFSRC_CURRENT_LEVEL),
		 readl(v->dvfsrc + DVFSRC_LEVEL_MASK),
		 v->spm ? readl(v->spm + SPM_SW_FLAG_0) : 0,
		 v->spm ? readl(v->spm + SPM_DVFS_LEVEL) : 0);
}

static void dvfsrc_apply_ddr(struct cpu_view *v, int opp)
{
	u32 sw_req, level, vcore;

	if (!v || !v->dvfsrc || !v->dvfsrc_ready)
		return;
	if (opp < 0 || opp > 7) {
		/* Release only the AP floor after CPUFreq has taken over. */
		level = READ_ONCE(v->registered) ? 0 : 1;
		vcore = level;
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
	guard(mutex)(&v->register_lock);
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

	/* EMI (0x10219000) and SUB_EMI (0x1021d000): enable CONM/CONN[31:24]=0x00 DCM
	 * on BOTH channels symmetrically, matching stock 4.14 mtk_dcm_autogen.c!
	 */
	emi = ioremap(0x10219000, 0x1000);
	if (emi) {
		writel(readl(emi + 0x60) & ~0xff000000U, emi + 0x60);
		writel(readl(emi + 0x68) & ~0xff000000U, emi + 0x68);
		iounmap(emi);
	}
	emi = ioremap(0x1021d000, 0x1000);
	if (emi) {
		writel(readl(emi + 0x60) & ~0xff000000U, emi + 0x60);
		writel(readl(emi + 0x68) & ~0xff000000U, emi + 0x68);
		iounmap(emi);
	}

	/* Query ATF MTK_SIP_MTK_LPM_CONTROL (0xC2000507) MCUSYS_STATUS_PDN first */
	arm_smccc_smc(MTK_SIP_MTK_LPM_CONTROL, MT_LPM_SMC_MAGIC | 0,
		      MT_LPM_SMC_ACT_GET, BIT(0), 0, 0, 0, 0, &res);
	v->lpm_smc_status = (u32)res.a0;

	/* MCUPM Mbox3 (0x1031fec0) handshake matching 4.14 mtk_lp_plat_apmcu_mbox.c:
	 * only program Mbox3 if MCUPM firmware task is running (task_sta != 0).
	 */
	if (v->mcupm) {
		u32 sta = readl(v->mcupm + APMCU_MCUPM_MBOX_TASK_STA * 4);
		if (sta) {
			writel(2, v->mcupm + APMCU_MCUPM_MBOX_ARMPLL_MODE * 4);  /* MCUPM_ARMPLL_OFF */
			writel(2, v->mcupm + APMCU_MCUPM_MBOX_BUCK_MODE * 4);    /* MCUPM_BUCK_OFF_MODE */
			writel(0xf, v->mcupm + APMCU_MCUPM_MBOX_PWR_CTRL_EN * 4);/* MCUSYS|BUCK|ARMPLL|CM */
			writel(1, v->mcupm + APMCU_MCUPM_MBOX_AP_READY * 4);     /* AP_READY=1 */
			mb();
			dev_info(v->dev, "MCUPM Mbox3 LPM enabled (task_sta=%u lpm_smc=0x%x)\n",
				 sta, v->lpm_smc_status);
		} else {
			dev_warn(v->dev, "MCUPM Mbox3 not ready (task_sta=0), skipping Mbox3 LPM\n");
		}
	}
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
	u32 dvfsrc_mask = v->dvfsrc ? readl(v->dvfsrc + DVFSRC_LEVEL_MASK) : 0;
	u32 md_hrt = v->dvfsrc ? (readl(v->dvfsrc + DVFSRC_DEBUG_STA_3) & 0x3ff) : 0;
	u32 srclken_cfg = v->srclken ? readl(v->srclken + 0x0) : 0;
	u32 srclken_c1 = v->srclken ? readl(v->srclken + 0x4) : 0;
	u32 srclken_sub = v->srclken ? readl(v->srclken + 0x18) : 0;
	u32 spm_pwr_sta = v->spm ? readl(v->spm + 0x16c) : 0;
	u32 spm_sw0 = v->spm ? readl(v->spm + SPM_SW_FLAG_0) : 0;
	u32 spm_dvfs = v->spm ? readl(v->spm + SPM_DVFS_LEVEL) : 0;

	u32 mcupm_pwr = v->mcupm ? readl(v->mcupm + APMCU_MCUPM_MBOX_PWR_CTRL_EN * 4) : 0;
	u32 mcupm_sta = v->mcupm ? readl(v->mcupm + APMCU_MCUPM_MBOX_TASK_STA * 4) : 0;

	return sysfs_emit(buf,
		"dcm=%u infra=0x%x peri=0x%x dvfsrc_ready=%u dram_type=%d basic=0x%x cur=0x%x req3=0x%x mask=0x%x md_hrt=0x%x srclken=0x%x,0x%x,0x%x spm_pwr=0x%x spm_sw0=0x%x spm_dvfs=0x%x mcupm=0x%x,sta=%u lpm_smc=0x%x vmd1=%02x,%02x,%02x,%02x\n",
		v->dcm_enabled, infra_dcm, peri_dcm,
		v->dvfsrc_ready, v->dvfsrc_dram_type, dvfsrc_basic, dvfsrc_cur, dvfsrc_req3,
		dvfsrc_mask, md_hrt,
		srclken_cfg, srclken_c1, srclken_sub, spm_pwr_sta, spm_sw0, spm_dvfs,
		mcupm_pwr, mcupm_sta, v->lpm_smc_status,
		v->vmd1_vosel[0], v->vmd1_vosel[1], v->vmd1_vosel[2], v->vrfdig_vosel);
}
static DEVICE_ATTR_RO(mtk_power);

static const struct proc_ops dram_proc_ops = {
	.proc_open = dram_open,
	.proc_read = seq_read,
	.proc_write = dram_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int set_domains(struct cpu_view *v, int policy, int index, u8 mode);

static int cci_show(struct seq_file *m, void *unused)
{
	struct cpu_view *v = m->private;

	guard(mutex)(&v->lock);
	seq_printf(m, "%u\n", v->cci_mode);
	return 0;
}

static int cci_open(struct inode *inode, struct file *file)
{
	return single_open(file, cci_show, pde_data(inode));
}

static ssize_t cci_write(struct file *file, const char __user *buf,
			 size_t count, loff_t *pos)
{
	struct seq_file *m = file->private_data;
	struct cpu_view *v = m->private;
	unsigned int mode;
	int ret;

	if (kstrtouint_from_user(buf, count, 0, &mode) || mode > 1)
		return -EINVAL;
	guard(mutex)(&v->register_lock);
	guard(mutex)(&v->lock);
	if (!v->registered || !v->tracked || v->stopping)
		return -EBUSY;
	ret = set_domains(v, -1, 0, mode);
	return ret ? ret : count;
}

static const struct proc_ops cci_proc_ops = {
	.proc_open = cci_open,
	.proc_read = seq_read,
	.proc_write = cci_write,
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

	v->cpufreq_dir = proc_mkdir("cpufreq", NULL);
	if (v->cpufreq_dir)
		proc_create_data("cpufreq_cci_mode", 0644, v->cpufreq_dir, &cci_proc_ops, v);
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
	proc_remove(v->cpufreq_dir);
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

/* Exact stock 4.14 MT6893 26G26G per-core total power (uW = dyn_pwr + lkg_pwr)
 * from mtk_unified_power_data_mt6893.h for Linux 6.18 EAS Energy Model.
 */
static const unsigned long chopin_em_power_uw[3][16] = {
	/* Little (CPU 0-3, 500..2000 MHz) */
	{ 38118, 41115, 45692, 50570, 57661, 63434, 69547, 76025,
	  91716, 101501, 111894, 119982, 130858, 142301, 151083, 176025 },
	/* Big (CPU 4-6, 437..2600 MHz) */
	{ 176400, 209990, 265306, 310890, 349773, 414552, 461900, 499543,
	  531145, 584487, 640352, 702523, 827591, 926731, 1034856, 1103326 },
	/* Prime (CPU 7, 659..2600 MHz) */
	{ 284261, 368462, 437677, 497082, 553728, 613920, 698367, 766101,
	  817578, 893088, 967666, 1031591, 1169171, 1275056, 1388531, 1469964 },
};

static int chopin_em_active_power(struct device *dev, unsigned long *power,
				  unsigned long *freq)
{
	int pol = dev->id < 4 ? 0 : dev->id < 7 ? 1 : 2;
	const struct cpufreq_frequency_table *tbl =
		pol == 0 ? little_table : pol == 1 ? big_table : prime_table;
	int i;

	for (i = 0; i < 16; i++) {
		if (tbl[i].frequency >= *freq) {
			*freq = tbl[i].frequency;
			*power = chopin_em_power_uw[pol][i];
			return 0;
		}
	}
	return -EINVAL;
}

static void chopin_register_em(struct cpufreq_policy *p)
{
	struct cpu_view *v = p->driver_data;
	struct em_data_callback em_cb = EM_DATA_CB(chopin_em_active_power);
	struct device *cpu_dev = get_cpu_device(p->cpu);

	if (!v || !v->tracked || !cpu_dev || em_pd_get(cpu_dev))
		return;
	em_dev_register_perf_domain(cpu_dev, 16, &em_cb, p->related_cpus, true);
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
	/* Match stock 4.14 schedutil 1ms rate limit & 1us transition latency */
	p->cpuinfo.transition_latency = 1000;
	p->transition_delay_us = 1000;
	scoped_guard(mutex, &v->qos_lock) {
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
			unsigned int init_cap;

			init_cap = READ_ONCE(v->cap) ?: v->ceiling;
			ret = freq_qos_add_request(&p->constraints, q, FREQ_QOS_MAX, init_cap);
			if (ret < 0) {
				v->ppm_qos_active[pol] = false;
				freq_qos_remove_request(&v->ppm_max_req[pol]);
				freq_qos_remove_request(&v->ppm_min_req[pol]);
				return ret;
			}
			WRITE_ONCE(v->cap, init_cap);
			if (pol == 1)
				v->constraint_big = true;
			else
				v->constraint_prime = true;
		}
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
	bool stop_cooling = false;

	scoped_guard(mutex, &v->qos_lock) {
		if (pol == 1 && v->constraint_big) {
			v->constraint_big = false;
			freq_qos_remove_request(&v->qos_big);
		} else if (pol == 2 && v->constraint_prime) {
			v->constraint_prime = false;
			freq_qos_remove_request(&v->qos_prime);
		}
		stop_cooling = !v->constraint_big && !v->constraint_prime;
		if (v->ppm_qos_active[pol]) {
			v->ppm_qos_active[pol] = false;
			freq_qos_remove_request(&v->ppm_max_req[pol]);
			freq_qos_remove_request(&v->ppm_min_req[pol]);
		}
	}
	if (stop_cooling)
		cancel_delayed_work_sync(&v->cooling);
}

#define A78_IDLE_MS 200

/* Keep the sampler off the A78s, and stop sampling once both are down. */
static void queue_idle_check(struct cpu_view *v)
{
	queue_delayed_work_on(0, system_freezable_wq, &v->idle_work,
			      msecs_to_jiffies(A78_IDLE_MS) + 1);
}

static bool a78_idle(struct cpu_view *v, unsigned int cpu)
{
	unsigned int i = cpu - 4;
	u64 wall, idle = get_cpu_idle_time(cpu, &wall, 1);
	u64 elapsed = wall - v->wall_us[i];
	u64 slept = idle - v->idle_us[i];
	bool valid = v->wall_us[i] && wall > v->wall_us[i] && idle >= v->idle_us[i];

	v->wall_us[i] = wall;
	v->idle_us[i] = idle;
	/* NOHZ rounds both cumulative counters down to microseconds. */
	return valid && elapsed >= A78_IDLE_MS * USEC_PER_MSEC &&
	       slept >= elapsed - 1 && slept <= elapsed + 1 && available_idle_cpu(cpu);
}

static bool check_idle_policy(struct cpu_view *v, unsigned int first)
{
	struct cpufreq_policy *p __free(put_cpufreq_policy) = NULL;
	struct freq_qos_request limit = {};
	unsigned int cpu, last = (first == 4) ? 6 : first;
	bool idle = true;

	for (cpu = first; cpu <= last && !p; cpu++)
		p = cpufreq_cpu_get(cpu);
	if (!p)
		return false;
	guard(cpufreq_policy_write)(p);
	if (policy_is_inactive(p) || p->driver_data != v || !p->governor ||
	    strcmp(p->governor->name, "schedutil") ||
	    READ_ONCE(p->cur) <= p->cpuinfo.min_freq)
		return false;

	for_each_cpu(cpu, p->cpus)
		if (!a78_idle(v, cpu))
			idle = false;
	if (!idle || READ_ONCE(p->cur) <= p->min)
		return true;

	/* The policy rwsem alone does not exclude sugov_work(). Apply a
	 * transient ceiling through sugov_limits() under its work_lock.
	 * The core owns transition accounting and policy_target() still
	 * retunes and verifies the PLLs before releasing either rail vote.
	 * Restore the original limits before unlocking, even on PLL error.
	 */
	if (freq_qos_add_request(&p->constraints, &limit, FREQ_QOS_MAX, p->min) >= 0) {
		refresh_frequency_limits(p);
		freq_qos_remove_request(&limit);
		refresh_frequency_limits(p);
	}
	return READ_ONCE(p->cur) > p->cpuinfo.min_freq;
}

static void check_idle(struct work_struct *work)
{
	struct cpu_view *v = container_of(to_delayed_work(work), struct cpu_view, idle_work);
	bool retry;

	/* Never enter cpufreq while holding v->lock. */
	retry = check_idle_policy(v, 7);
	retry |= check_idle_policy(v, 4);
	guard(mutex)(&v->lock);
	if (retry && !v->stopping && !v->fault && !v->errors)
		queue_idle_check(v);
}

/* Update all votes under the same lock. Raise CCI before a faster CPU
 * and slow it only after the CPU transition is confirmed. A failed PLL
 * switch leaves its higher voltage in place.
 */
static int set_domains(struct cpu_view *v, int policy, int index, u8 mode)
{
	u8 idx[3];
	const struct cpufreq_frequency_table *cci;
	unsigned int sp, old_cci;
	int ret;

	lockdep_assert_held(&v->lock);
	memcpy(idx, v->opp_idx, sizeof(idx));
	if (policy >= 0)
		idx[policy] = 15 - index;
	cci = &cci_table[cci_map[mode][min(idx[1], idx[2])][idx[0]]];
	sp = max(little_table[15 - idx[0]].driver_data, cci->driver_data);
	old_cci = domain_rate(v, 5);
	if (!old_cci || v->fault || v->errors)
		return -EIO;
	if (sp > v->sp_selector) {
		ret = track_rails(v, true, sp);
		if (ret)
			return ret;
	}
	if (cci->frequency > old_cci) {
		ret = retune_sp(v, 5, cci->frequency);
		if (ret)
			return ret;
	}
	switch (policy) {
	case 0:
		ret = retune_sp(v, 0, little_table[index].frequency);
		break;
	case 1:
		ret = retune_a78(v, 1, 3, big_table[index].frequency);
		break;
	case 2:
		ret = retune_a78(v, 4, 4, prime_table[index].frequency);
		break;
	default: /* Mode change or first handoff, no CPU clock change. */
		ret = 0;
	}
	if (ret)
		return ret;
	memcpy(v->opp_idx, idx, sizeof(idx));
	if (cci->frequency < old_cci) {
		ret = retune_sp(v, 5, cci->frequency);
		if (ret)
			goto down_failed;
	}
	v->cci_mode = mode;
	if (sp < v->sp_selector) {
		ret = track_rails(v, true, sp);
		if (ret)
			goto down_failed;
	}
	return 0;

down_failed:
	dev_err_ratelimited(v->dev, "CCI/SP downshift failed: %d\n", ret);
	/* A completed CPU change must be reported to the governor. */
	return policy < 0 ? ret : 0;
}

static int policy_target(struct cpufreq_policy *p, unsigned int index)
{
	struct cpu_view *v = p->driver_data;
	int pol = p->cpu < 4 ? 0 : p->cpu < 7 ? 1 : 2;
	u32 rate = p->freq_table[index].frequency;

	guard(mutex)(&v->lock);
	if (v->stopping)
		return -EBUSY;
	if (v->tracked && !v->fault && !v->errors) {
		int ret = set_domains(v, pol, index, v->cci_mode);

		if (!ret && pol && index && READ_ONCE(v->registered))
			queue_idle_check(v);
		return ret;
	}
	if (!pol)
		return rate == domain_rate(v, 0) ? 0 : -EIO;
	if ((v->errors || v->fault) && (rate > 730000 ||
	    rate > domain_rate(v, pol == 1 ? 1 : 4)))
		return -EIO;
	return pol == 1 ? retune_a78(v, 1, 3, rate) : retune_a78(v, 4, 4, rate);
}

static int restore_boot(struct cpu_view *v)
{
	int ret;

	/* The two A78 policies may be running at different frequencies. */
	ret = retune_a78(v, 1, 3, 730000);
	if (!ret)
		ret = retune_a78(v, 4, 4, 730000);
	if (!ret && v->tracked)
		ret = track_rails(v, true, CPU_CEILING);
	if (!ret && v->tracked)
		ret = retune_sp(v, 0, 1791000);
	if (!ret && v->tracked)
		ret = retune_sp(v, 5, 800000);
	if (!ret && v->tracked)
		ret = track_rails(v, true, SP_HANDOFF);
	if (ret)
		dev_err(v->dev, "CPU boot handoff failed: %d\n", ret);
	return ret;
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
	if (feedback(v, false, &r) || r.cpu != CPU_BOOT || r.sram != CPU_BOOT + SRAM_MARGIN)
		return -ERANGE;
	return feedback(v, true, &r) || r.cpu != SP_HANDOFF ? -ERANGE : 0;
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
	rc = track_rails(v, false, CPU_BOOT + 4);
	if (!rc)
		rc = track_rails(v, false, CPU_BOOT);
	v->tracked = false;
	v->tested = !rc;
	return rc;
}

static int chopin_cpu_register_policy(struct cpu_view *v, bool tracked,
				      unsigned int ceiling)
{
	int ret;

	if (v->registered)
		return 0;
	ret = initial_check(v);
	if (ret)
		return ret;
	if (tracked && !v->tested) {
		ret = check_supply_control(v);
		if (ret)
			return ret;
	}
	v->tracked = tracked;
	v->ceiling = ceiling;
	v->sel_big = CPU_BOOT;
	v->sel_prime = CPU_BOOT;
	v->cur_sel = CPU_BOOT;
	if (v->tracked) {
		guard(mutex)(&v->lock);

		/* Firmware indices descend. Move onto those same OPPs before
		 * cpufreq_stats looks up the initial policy frequencies.
		 */
		v->opp_idx[0] = 1;  /* 1791 -> 1800 */
		v->opp_idx[1] = 13; /* 730 -> 902 */
		v->opp_idx[2] = 14; /* 730 -> 921 */
		ret = track_rails(v, true, CPU_CEILING);
		if (!ret)
			ret = set_domains(v, -1, 0, v->cci_mode);
		if (!ret)
			ret = retune_sp(v, 0, little_table[15 - v->opp_idx[0]].frequency);
		if (!ret)
			ret = retune_a78(v, 1, 3, big_table[15 - v->opp_idx[1]].frequency);
		if (!ret)
			ret = retune_a78(v, 4, 4, prime_table[15 - v->opp_idx[2]].frequency);
		if (!ret && (v->fault || v->errors))
			ret = -EIO;
		if (ret) {
			restore_boot(v);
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
		.register_em = chopin_register_em,
	};
	if (v->tracked)
		v->driver.flags |= CPUFREQ_NEED_UPDATE_LIMITS;
	ret = cpufreq_register_driver(&v->driver);
	if (ret) {
		guard(mutex)(&v->lock);
		restore_boot(v);
		return ret;
	}
	WRITE_ONCE(v->registered, true);
	if (v->tracked)
		queue_idle_check(v);
	dvfsrc_apply_ddr(v, v->dram_opp);
	dev_info(v->dev, "chopin-cpu: cpufreq registered automatically (tracked=%u ceiling=%u)\n",
		 v->tracked, v->ceiling);
	return 0;
}

static void chopin_cpu_boot_reg(struct work_struct *work)
{
	struct cpu_view *v = container_of(to_delayed_work(work), struct cpu_view, boot_reg);
	int ret;

	guard(mutex)(&v->register_lock);
	if (v->registered || v->stopping)
		return;
	ret = chopin_cpu_register_policy(v, true, 2600000);
	if (ret && !v->stopping) {
		dev_warn_ratelimited(v->dev, "chopin-cpu: auto-register deferred (%d), retrying\n", ret);
		queue_delayed_work(system_freezable_wq, &v->boot_reg, msecs_to_jiffies(1000));
	}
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
		    v->max_selector < big_table[9].driver_data || v->stopping)
			return -EAGAIN;
		v->ceiling = 2600000;
		mod_delayed_work(system_freezable_wq, &v->cooling, 0);
		return count;
	}
	if (v->registered)
		return -EALREADY;
	if (sysfs_streq(buf, "rail-test") && !v->tested) {
		ret = initial_check(v);
		if (!ret)
			ret = check_supply_control(v);
		return ret ? ret : count;
	}
	if (!sysfs_streq(buf, "start") && !sysfs_streq(buf, "balanced") &&
	    !sysfs_streq(buf, "performance"))
		return -EINVAL;
	ret = chopin_cpu_register_policy(v, !sysfs_streq(buf, "start"),
					 sysfs_streq(buf, "start") ? 1162000 :
					 sysfs_streq(buf, "performance") ? 2600000 : 1740000);
	return ret ? ret : count;
}
static struct device_attribute dev_attr_policy = __ATTR(policy, 0600, policy_show, policy_store);

static void chopin_cpu_stop(struct platform_device *pdev)
{
	struct cpu_view *v = platform_get_drvdata(pdev);

	scoped_guard(mutex, &v->register_lock) {
		scoped_guard(mutex, &v->lock) {
			v->stopping = true;
			if (v->registered)
				restore_boot(v);
		}
	}
	/* Release register_lock BEFORE cancelling boot_reg to avoid AB-BA deadlock. */
	cancel_delayed_work_sync(&v->boot_reg);
	cancel_delayed_work_sync(&v->idle_work);
	cancel_delayed_work_sync(&v->cooling);
}

static void chopin_cpu_remove(struct platform_device *pdev)
{
	struct cpu_view *v = platform_get_drvdata(pdev);

	/* Remove procfs writers BEFORE tearing down cpufreq QoS requests. */
	ppm_proc_exit(v);
	chopin_cpu_stop(pdev);
	if (v->registered)
		cpufreq_unregister_driver(&v->driver);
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

/* The SP slave's VBUCK1 powers MFG. The stock SPMI bus is reserved,
 * so expose just this buck to the regulator core under the same PMIF
 * lock as CPUFreq. VBUCK3 and the other enable bits must be preserved.
 */
static int vgpu_enabled(struct regulator_dev *rdev)
{
	struct cpu_view *v = rdev_get_drvdata(rdev);
	u8 en;
	int ret;

	guard(mutex)(&v->lock);
	ret = read_buck(v, MT6315_SP, MT6315_BUCK_TOP_CON0, &en);
	return ret ?: !!(en & BIT(0));
}

static int vgpu_switch(struct regulator_dev *rdev, bool on)
{
	struct cpu_view *v = rdev_get_drvdata(rdev);
	u8 val;
	int ret, i;

	guard(mutex)(&v->lock);
	ret = write_buck(v, MT6315_SP, on ? MT6315_BUCK_TOP_CON0_SET :
			 MT6315_BUCK_TOP_CON0_CLR, BIT(0));
	if (ret)
		return ret;
	for (i = 0; i < 20; i++) {
		usleep_range(50, 80);
		ret = read_buck(v, MT6315_SP, MT6315_VBUCK1_DBG4, &val);
		if (ret || !!(val & BIT(0)) == on)
			return ret;
	}
	return -ETIMEDOUT;
}

static int vgpu_enable(struct regulator_dev *rdev)
{
	return vgpu_switch(rdev, true);
}

static int vgpu_disable(struct regulator_dev *rdev)
{
	return vgpu_switch(rdev, false);
}

static int vgpu_get_sel(struct regulator_dev *rdev)
{
	struct cpu_view *v = rdev_get_drvdata(rdev);
	u8 val, en;
	int ret;

	guard(mutex)(&v->lock);
	ret = read_buck(v, MT6315_SP, MT6315_VBUCK1_DBG4, &en);
	if (ret)
		return ret;
	ret = read_buck(v, MT6315_SP, en & BIT(0) ? MT6315_VBUCK1_DBG0 :
			MT6315_BUCK_TOP_ELR0, &val);
	return ret ?: val;
}

static int vgpu_set_sel(struct regulator_dev *rdev, unsigned int sel)
{
	struct cpu_view *v = rdev_get_drvdata(rdev);
	u8 val, en;
	int ret;

	if (sel < 88 || sel > 120)
		return -EINVAL;
	guard(mutex)(&v->lock);
	ret = write_buck(v, MT6315_SP, MT6315_BUCK_TOP_ELR0, sel);
	if (ret)
		return ret;
	usleep_range(120, 160);
	ret = read_buck(v, MT6315_SP, MT6315_VBUCK1_DBG4, &en);
	if (ret)
		return ret;
	ret = read_buck(v, MT6315_SP, en & BIT(0) ? MT6315_VBUCK1_DBG0 :
			MT6315_BUCK_TOP_ELR0, &val);
	return ret ?: (val == sel ? 0 : -EIO);
}

static const struct regulator_ops vgpu_ops = {
	.enable = vgpu_enable,
	.disable = vgpu_disable,
	.is_enabled = vgpu_enabled,
	.get_voltage_sel = vgpu_get_sel,
	.set_voltage_sel = vgpu_set_sel,
	.list_voltage = regulator_list_voltage_linear,
	.map_voltage = regulator_map_voltage_linear,
};

static const struct regulator_desc vgpu_desc = {
	.name = "7_vbuck1",
	.of_match = "buck-vgpu",
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.ops = &vgpu_ops,
	.n_voltages = 192,
	.uV_step = CPU_UV_STEP,
};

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
	    (!of_property_read_bool(of_root, "xiaomi,chopin-fixed-scanout") &&
	     !of_property_read_bool(of_root, "xiaomi,chopin-native-drm")))
		return -ENODEV;
	v = devm_kzalloc(dev, sizeof(*v), GFP_KERNEL);
	if (!v)
		return -ENOMEM;
	v->dev = dev;
	mutex_init(&v->lock);
	mutex_init(&v->register_lock);
	mutex_init(&v->qos_lock);
	raw_spin_lock_init(&v->mux_lock);
	v->sp_selector = SP_HANDOFF;
	v->cur_sel = CPU_BOOT;
	INIT_DELAYED_WORK(&v->cooling, cool_big);
	INIT_DELAYED_WORK(&v->idle_work, check_idle);
	INIT_DELAYED_WORK(&v->boot_reg, chopin_cpu_boot_reg);
	v->sram = devm_regulator_get_optional(dev, "sram");
	if (IS_ERR(v->sram))
		return dev_err_probe(dev, PTR_ERR(v->sram), "missing A78 SRAM supply\n");
	v->sram2 = devm_regulator_get_optional(dev, "sram2");
	if (IS_ERR(v->sram2)) {
		if (PTR_ERR(v->sram2) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(v->sram2), "A55 SRAM supply\n");
		v->sram2 = NULL;
	}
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
	ret = regmap_read(v->pmic, MT6359P_HWCID, &v->pmic_hwcid);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read PMIC HWCID\n");
	if (v->pmic_hwcid < MT6359P_CHIP_VER || v->pmic_hwcid >> 8 != 0x59)
		return dev_err_probe(dev, -ENODEV, "unexpected PMIC %04x\n", v->pmic_hwcid);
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
	v->spm = devm_ioremap(dev, 0x10006000, 0x1000);
	v->mcupm = devm_ioremap(dev, MCUPM_MBOX3_BASE, 0xa0);
	if (!v->pll || !v->mux || !v->infra || !v->top)
		return -ENOMEM;
	chopin_vmd1_pmic_record(v);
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
	node = of_get_child_by_name(dev->of_node, "buck-vgpu");
	if (node) {
		struct regulator_config cfg = { .dev = dev, .driver_data = v };
		struct regulator_dev *rdev;

		of_node_put(node);
		rdev = devm_regulator_register(dev, &vgpu_desc, &cfg);
		if (IS_ERR(rdev))
			return dev_err_probe(dev, PTR_ERR(rdev), "SP VBUCK1 regulator\n");
	}
	ret = devm_device_add_group(dev, &cpu_group);
	if (ret)
		return ret;
	ppm_proc_init(v);
	/* Register full tracked 3-cluster CPUFreq automatically at boot,
	 * matching stock 4.14 without requiring any userspace admission script.
	 */
	queue_delayed_work(system_freezable_wq, &v->boot_reg, msecs_to_jiffies(500));
	return 0;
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
MODULE_DESCRIPTION("Chopin CPUFreq, CCI DVFS and shared PMIF rail control");
