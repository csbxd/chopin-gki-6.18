// SPDX-License-Identifier: GPL-2.0
/*
 * MT6893 (chopin) Real APUSYS Power Controller for GKI 6.18
 *
 * Binds to DT node "mediatek,apusys_power" so reviser (19021000) and mnoc
 * (1906e000) probe cleanly without -EPROBE_DEFER, and performs real hardware
 * power sequencing:
 *  - MT6359P PMIC rails via pwrap regmap: VPROC1 (VVPU), VPROC2 (VMDLA),
 *    VSRAM_MD (VSRAM_APU), enforcing VSRAM >= max(VVPU, VMDLA) and inter-buck
 *    delta constraints.
 *  - SPM wakeup/sleep handshake (EXT_BUCK_ISO 0x39C, SPM_CROSS_WAKE_M01_REQ
 *    0x670, OTHER_PWR_STATUS 0x178 bit 5).
 *  - APU RPC (0x190f0000) hw_init_setting, SW FIFO domain MTCMOS control
 *    (VPU0=2, VPU1=3, VPU2=4, MDLA0=6, MDLA1=7), and sleep request.
 *  - TOPCKGEN (0x10000000) atomic SET/CLR/UPD mux control for DSP/DSP1/2/3/
 *    DSP6/DSP7/IPU_IF + APMIXEDSYS (0x1000c000) APUPLL frequency scaling.
 *  - Subsystem clock gates: APU_VCORE (0x19029000), APU_CONN (0x19020000),
 *    APU0/1/2 (0x19030100/1100/2100), APU_MDLA0/1 (0x19034000/8000).
 *  - Ordered power-on callbacks (IOMMU -> REVISOR -> MNOC -> DEVAPC) and
 *    reverse power-off callbacks on APU TOP transitions.
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/math64.h>
#include <linux/mfd/mt6359/registers.h>
#include <linux/mfd/mt6359p/registers.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/thermal.h>

#include "apusys_power.h"
#include "chopin_apu_power.h"
#include "chopin_apu_iommu.h"

/* Physical bases on MT6893 */
#define TOPCKGEN_PA		0x10000000UL
#define SPM_PA			0x10006000UL
#define APMIXED_PA		0x1000c000UL
#define APU_CONN_PA		0x19020000UL
#define APU_VCORE_PA		0x19029000UL
#define APU_VPU0_PA		0x19030000UL
#define APU_VPU1_PA		0x19031000UL
#define APU_VPU2_PA		0x19032000UL
#define APU_MDLA0_PA		0x19034000UL
#define APU_MDLA1_PA		0x19038000UL
#define APU_RPC_PA		0x190f0000UL
#define APU_PCU_PA		0x190f1000UL

/* SPM offsets */
#define SPM_OTHER_PWR_STATUS	0x178
#define SPM_VPU_PWR_STA_BIT	BIT(5)
#define SPM_BUCK_ISOLATION	0x39c
#define SPM_APU_BUCK_ISO_MASK	(BIT(0) | BIT(5))
#define SPM_CROSS_WAKE_M01_REQ	0x670
#define SPM_APMCU_WAKEUP_APU	BIT(0)

/* APU RPC offsets (0x190f0000) */
#define APU_RPC_TOP_CON		0x000
#define APU_RPC_TOP_SEL		0x004
#define APU_RPC_SW_FIFO_WE	0x008
#define APU_RPC_INTF_PWR_RDY	0x044
#define APU_RPC_PWR_CON2	0x108
#define APU_RPC_PWR_CON3	0x10c
#define APU_RPC_PWR_CON4	0x110
#define APU_RPC_PWR_CON6	0x118
#define APU_RPC_PWR_CON7	0x11c
#define APU_RPC_SW_TYPE0	0x200
#define APU_RPC_SW_TYPE2	0x220
#define APU_RPC_SW_TYPE3	0x230
#define APU_RPC_SW_TYPE4	0x240
#define APU_RPC_SW_TYPE6	0x260
#define APU_RPC_SW_TYPE7	0x270

/* TOPCKGEN offsets (0x10000000) */
#define CLK_CFG_UPDATE		0x004
#define CLK_CFG_3		0x040
#define CLK_CFG_3_SET		0x044
#define CLK_CFG_3_CLR		0x048
#define CLK_CFG_4		0x050
#define CLK_CFG_4_SET		0x054
#define CLK_CFG_4_CLR		0x058
#define CLK_CFG_5		0x060
#define CLK_CFG_5_SET		0x064
#define CLK_CFG_5_CLR		0x068

/* APMIXEDSYS APUPLL offsets (0x1000c000) */
#define APUPLL_CON0		0x3a0
#define APUPLL_CON1		0x3a4
#define APUPLL_CON3		0x3ac
#define PLL_EN			BIT(0)
#define PLL_PWR_ON		BIT(0)
#define PLL_ISO_EN		BIT(1)
#define PLL_PCW_CHG		BIT(31)

/* Subsystem CG registers (active-low: write CLR to ungate, SET to gate) */
#define CG_CON			0x000
#define CG_SET			0x004
#define CG_CLR			0x008
#define VPU_CG_CON		0x100
#define VPU_CG_SET		0x104
#define VPU_CG_CLR		0x108
#define APU_VCORE_CG_MASK	0x0000000fU
#define APU_CONN_CG_MASK	0x0003fffeU
#define APU_VPU_CG_MASK		0x00000007U
#define APU_MDLA_CG_MASK	0x00007fffU

/* MT6359/MT6359P PMIC voltage encodings */
#define MT6359_BUCK_MIN_UV	400000U
#define MT6359_BUCK_MAX_UV	1193750U
#define MT6359_SRAM_MIN_UV	500000U
#define MT6359_SRAM_MAX_UV	1100000U
#define MT6359_STEP_UV		6250U
#define MT6359P_CHIP_VER_ID	0x5930U

#define VSRAM_LOW_UV		750000U
#define VSRAM_HIGH_UV		825000U
#define VSRAM_TRANS_UV		750000U
#define VVPU_DEF_UV		575000U
#define VMDLA_DEF_UV		575000U

#define APU_NUM_OPPS		6

struct apu_opp_row {
	u32 vpu_khz;
	u32 vpu_uv;
	u32 mdla_khz;
	u32 mdla_uv;
	u32 conn_khz;
	u32 iommu_khz;
	u32 ipuif_khz;
};

/* Verified MT6893 dvfs_table_b0 from 4.14 apusys_power_cust.c */
static const struct apu_opp_row mt6893_opps[APU_NUM_OPPS] = {
	/* OPP 0: Max performance */
	{ 832000, 800000, 800000, 800000, 687500, 624000, 550000 },
	/* OPP 1 */
	{ 832000, 800000, 800000, 800000, 687500, 624000, 499200 },
	/* OPP 2 */
	{ 728000, 750000, 700000, 750000, 550000, 550000, 458333 },
	/* OPP 3 */
	{ 624000, 700000, 572000, 700000, 458333, 458333, 416000 },
	/* OPP 4 */
	{ 499200, 650000, 457000, 650000, 312000, 312000, 312000 },
	/* OPP 5: Low-power default */
	{ 273000, 575000, 280000, 575000, 208000, 208000, 273000 },
};

struct apu_mux_desc {
	u32 cfg;
	u32 set;
	u32 clr;
	u8 shift;
	u8 pdn_bit;
	u8 upd_bit;
};

enum apu_mux_id {
	MUX_DSP = 0,	/* APU_CONN */
	MUX_DSP1,	/* VPU0 */
	MUX_DSP2,	/* VPU1 */
	MUX_DSP3,	/* VPU2 */
	MUX_DSP6,	/* MDLA0 & MDLA1 */
	MUX_DSP7,	/* TOP_IOMMU */
	MUX_IPU_IF,	/* VCORE */
	MUX_COUNT,
};

static const struct apu_mux_desc apu_muxes[MUX_COUNT] = {
	[MUX_DSP]    = { CLK_CFG_3, CLK_CFG_3_SET, CLK_CFG_3_CLR,  0,  7, 12 },
	[MUX_DSP1]   = { CLK_CFG_3, CLK_CFG_3_SET, CLK_CFG_3_CLR,  8, 15, 13 },
	[MUX_DSP2]   = { CLK_CFG_3, CLK_CFG_3_SET, CLK_CFG_3_CLR, 16, 23, 14 },
	[MUX_DSP3]   = { CLK_CFG_3, CLK_CFG_3_SET, CLK_CFG_3_CLR, 24, 31, 15 },
	[MUX_DSP6]   = { CLK_CFG_4, CLK_CFG_4_SET, CLK_CFG_4_CLR, 16, 23, 18 },
	[MUX_DSP7]   = { CLK_CFG_4, CLK_CFG_4_SET, CLK_CFG_4_CLR, 24, 31, 19 },
	[MUX_IPU_IF] = { CLK_CFG_5, CLK_CFG_5_SET, CLK_CFG_5_CLR,  0,  7, 20 },
};

struct apu_pwr_cb {
	void (*on)(void *para);
	void (*off)(void *para);
};

struct apu_cooling {
	struct chopin_apu_pwr *pwr;
	u8 ceiling;
};

struct chopin_apu_pwr {
	struct device *dev;
	struct mutex lock;

	void __iomem *rpc;
	void __iomem *pcu;
	void __iomem *vcore;
	void __iomem *spm;
	void __iomem *topckgen;
	void __iomem *apmixed;
	void __iomem *conn;
	void __iomem *vpu[3];
	void __iomem *mdla[2];

	struct platform_device *pwrap_pdev;
	struct regmap *pmic;
	bool is_mt6359p;
	u32 vsram_en_reg;
	u32 vsram_mon_reg;
	u32 vsram_elr_reg;
	u32 vsram_vosel1_reg;

	bool initialized;
	bool buck_on;
	bool top_on;
	bool sleep_pending;
	struct apu_cooling cooling[2];
	bool apupll_on;
	bool mdla_clk_on;
	int top_ref;
	int user_ref[APUSYS_POWER_USER_NUM];
	u8 user_opp[APUSYS_DVFS_USER_NUM];
	struct platform_device *user_pdev[APUSYS_POWER_USER_NUM];
	struct apu_pwr_cb cbs[APUSYS_POWER_CALLBACK_USER_NUM];

	u32 cur_vvpu_uv;
	u32 cur_vmdla_uv;
	u32 cur_vsram_uv;
	u32 cur_apupll_khz;
	u32 cur_freq_khz[MUX_COUNT];
	u32 pwr_on_cnt;
	u32 pwr_off_cnt;
	u32 err_cnt;
};

static struct chopin_apu_pwr *g_pwr;

/* ---------- PMIC (MT6359 / MT6359P) Rail Helpers ---------- */

static u32 uv_to_sel(u32 uv, u32 min_uv, u32 max_uv)
{
	uv = clamp_t(u32, uv, min_uv, max_uv);
	return DIV_ROUND_UP(uv - min_uv, MT6359_STEP_UV);
}

static int pmic_set_rail_en(struct chopin_apu_pwr *p, u32 en_reg, bool en)
{
	if (!p->pmic)
		return 0;
	return regmap_update_bits(p->pmic, en_reg, BIT(0), en ? BIT(0) : 0);
}

static int pmic_set_rail_uv(struct chopin_apu_pwr *p, u32 elr_reg,
			    u32 min_uv, u32 max_uv, u32 uv)
{
	u32 sel;

	if (!p->pmic)
		return 0;
	sel = uv_to_sel(uv, min_uv, max_uv);
	return regmap_update_bits(p->pmic, elr_reg, 0x7f, sel);
}

static u32 pmic_read_rail_uv(struct chopin_apu_pwr *p, u32 dbg_reg,
			     u32 shift, u32 min_uv)
{
	unsigned int val = 0;

	if (!p->pmic)
		return 0;
	if (regmap_read(p->pmic, dbg_reg, &val))
		return 0;
	return min_uv + ((val >> shift) & 0x7f) * MT6359_STEP_UV;
}

static int apu_set_voltages_locked(struct chopin_apu_pwr *p,
				   u32 target_vvpu, u32 target_vmdla)
{
	u32 target_vsram;
	int ret = 0;
	bool raised = false;

	target_vvpu = clamp_t(u32, target_vvpu, 575000U, 800000U);
	target_vmdla = clamp_t(u32, target_vmdla, 575000U, 825000U);

	/* Enforce MT6893 inter-buck constraint: neither buck may sit at 575mV
	 * while the other is >= 800mV.
	 */
	if (target_vvpu >= 800000U && target_vmdla < 650000U)
		target_vmdla = 650000U;
	if (target_vmdla >= 800000U && target_vvpu < 650000U)
		target_vvpu = 650000U;

	/* VSRAM_APU must be >= max(VVPU, VMDLA) */
	target_vsram = (target_vvpu > 750000U || target_vmdla > 750000U)
		       ? VSRAM_HIGH_UV : VSRAM_LOW_UV;

	/* Raise VSRAM before raising core bucks */
	if (target_vsram > p->cur_vsram_uv) {
		ret |= pmic_set_rail_uv(p, p->vsram_elr_reg,
					MT6359_SRAM_MIN_UV, MT6359_SRAM_MAX_UV,
					target_vsram);
		p->cur_vsram_uv = target_vsram;
		raised = true;
		udelay(60);
	}

	if (target_vvpu != p->cur_vvpu_uv) {
		if (target_vvpu > p->cur_vvpu_uv)
			raised = true;
		ret |= pmic_set_rail_uv(p, MT6359_BUCK_VPROC1_ELR0,
					MT6359_BUCK_MIN_UV, MT6359_BUCK_MAX_UV,
					target_vvpu);
		p->cur_vvpu_uv = target_vvpu;
	}

	if (target_vmdla != p->cur_vmdla_uv) {
		if (target_vmdla > p->cur_vmdla_uv)
			raised = true;
		ret |= pmic_set_rail_uv(p, MT6359_BUCK_VPROC2_ELR0,
					MT6359_BUCK_MIN_UV, MT6359_BUCK_MAX_UV,
					target_vmdla);
		p->cur_vmdla_uv = target_vmdla;
	}

	if (raised)
		udelay(80);

	/* Lower VSRAM only after core bucks are <= 750mV */
	if (target_vsram < p->cur_vsram_uv) {
		ret |= pmic_set_rail_uv(p, p->vsram_elr_reg,
					MT6359_SRAM_MIN_UV, MT6359_SRAM_MAX_UV,
					target_vsram);
		p->cur_vsram_uv = target_vsram;
		udelay(40);
	}

	return ret;
}

static int apu_buck_on_locked(struct chopin_apu_pwr *p)
{
	int ret = 0;

	if (p->buck_on)
		return 0;

	/* Turn on VPROC1 (VVPU), VPROC2 (VMDLA), VSRAM_MD (VSRAM_APU) */
	ret |= pmic_set_rail_en(p, MT6359_BUCK_VPROC1_CON0, true);
	ret |= pmic_set_rail_en(p, MT6359_BUCK_VPROC2_CON0, true);
	ret |= pmic_set_rail_en(p, p->vsram_en_reg, true);
	udelay(200);

	/* Release buck isolation in SPM */
	writel(readl(p->spm + SPM_BUCK_ISOLATION) & ~SPM_APU_BUCK_ISO_MASK,
	       p->spm + SPM_BUCK_ISOLATION);

	/* Bring rails through VSRAM_TRANS_UV to safe default operating levels */
	p->cur_vsram_uv = 0;
	p->cur_vvpu_uv = 0;
	p->cur_vmdla_uv = 0;
	ret |= pmic_set_rail_uv(p, p->vsram_elr_reg,
				MT6359_SRAM_MIN_UV, MT6359_SRAM_MAX_UV,
				VSRAM_LOW_UV);
	udelay(40);
	ret |= pmic_set_rail_uv(p, MT6359_BUCK_VPROC1_ELR0,
				MT6359_BUCK_MIN_UV, MT6359_BUCK_MAX_UV,
				VVPU_DEF_UV);
	ret |= pmic_set_rail_uv(p, MT6359_BUCK_VPROC2_ELR0,
				MT6359_BUCK_MIN_UV, MT6359_BUCK_MAX_UV,
				VMDLA_DEF_UV);
	udelay(100);

	p->cur_vsram_uv = VSRAM_LOW_UV;
	p->cur_vvpu_uv = VVPU_DEF_UV;
	p->cur_vmdla_uv = VMDLA_DEF_UV;
	p->buck_on = true;
	return ret;
}

static int apu_buck_off_locked(struct chopin_apu_pwr *p)
{
	int ret = 0;

	if (!p->buck_on)
		return 0;

	/* Transition safely to 750mV before isolation and shutdown (4.14 sequence) */
	ret |= apu_set_voltages_locked(p, VSRAM_TRANS_UV, VSRAM_TRANS_UV);
	udelay(50);

	/* Enable buck isolation in SPM */
	writel(readl(p->spm + SPM_BUCK_ISOLATION) | SPM_APU_BUCK_ISO_MASK,
	       p->spm + SPM_BUCK_ISOLATION);

	/* Disable rails: VSRAM_MD first, then VPROC1/VPROC2 */
	ret |= pmic_set_rail_en(p, p->vsram_en_reg, false);
	ret |= pmic_set_rail_en(p, MT6359_BUCK_VPROC1_CON0, false);
	ret |= pmic_set_rail_en(p, MT6359_BUCK_VPROC2_CON0, false);

	p->buck_on = false;
	return ret;
}

/* ---------- TOPCKGEN Mux & APMIXEDSYS APUPLL Helpers ---------- */

/* Parent index lookup verified against 4.14 clk-mt6885.c dsp*_parents[] */
static u8 apu_freq_to_mux_idx(enum apu_mux_id id, u32 khz)
{
	switch (id) {
	case MUX_DSP: /* dsp_parents */
		if (khz >= 687500) return 15; /* mmpll_d4 */
		if (khz >= 624000) return 12; /* univpll_d4 */
		if (khz >= 550000) return 9;  /* mmpll_d5 */
		if (khz >= 458333) return 7;  /* mmpll_d6 */
		if (khz >= 312000) return 4;  /* univpll_d4_d2 */
		if (khz >= 273000) return 3;  /* mainpll_d4_d2 */
		if (khz >= 208000) return 2;  /* univpll_d6_d2 */
		return 0;                     /* clk26m */

	case MUX_DSP1:
	case MUX_DSP2:
	case MUX_DSP3: /* dsp1/2/3_parents */
		if (khz >= 832000) return 15; /* univpll_d3 */
		if (khz >= 728000) return 13; /* mainpll_d3 */
		if (khz >= 624000) return 12; /* univpll_d4 */
		if (khz >= 499200) return 8;  /* univpll_d5 */
		if (khz >= 312000) return 4;  /* univpll_d4_d2 */
		if (khz >= 273000) return 3;  /* mainpll_d4_d2 */
		if (khz >= 208000) return 2;  /* univpll_d6_d2 */
		return 0;                     /* clk26m */

	case MUX_DSP6: /* dsp6_parents (MDLA0/1; idx 15 = apupll_ck) */
		if (khz >= 832000) return 14; /* univpll_d3 */
		if (khz >= 728000) return 13; /* mainpll_d3 */
		if (khz >= 687500) return 12; /* mmpll_d4 */
		if (khz >= 624000) return 11; /* univpll_d4 */
		if (khz >= 546000) return 9;  /* mainpll_d4 */
		if (khz >= 499200) return 8;  /* univpll_d5 */
		if (khz >= 458333) return 7;  /* mmpll_d6 */
		if (khz >= 416000) return 6;  /* univpll_d6 */
		if (khz >= 364000) return 5;  /* mainpll_d6 */
		if (khz >= 312000) return 4;  /* univpll_d4_d2 */
		if (khz >= 273000) return 3;  /* mainpll_d4_d2 */
		if (khz >= 208000) return 2;  /* univpll_d6_d2 */
		return 0;                     /* clk26m */

	case MUX_DSP7: /* dsp7_parents (TOP_IOMMU) */
		if (khz >= 624000) return 13; /* univpll_d4 */
		if (khz >= 550000) return 10; /* mmpll_d5 */
		if (khz >= 458333) return 8;  /* mmpll_d6 */
		if (khz >= 312000) return 4;  /* univpll_d4_d2 */
		if (khz >= 273000) return 3;  /* mainpll_d4_d2 */
		if (khz >= 208000) return 2;  /* univpll_d6_d2 */
		return 0;                     /* clk26m */

	case MUX_IPU_IF: /* ipu_if_parents (VCORE) */
		if (khz >= 550000) return 11; /* mmpll_d5 */
		if (khz >= 499200) return 10; /* univpll_d5 */
		if (khz >= 458333) return 9;  /* mmpll_d6 */
		if (khz >= 416000) return 8;  /* univpll_d6 */
		if (khz >= 312000) return 5;  /* univpll_d4_d2 */
		if (khz >= 273000) return 4;  /* mainpll_d4_d2 */
		if (khz >= 208000) return 3;  /* univpll_d6_d2 */
		return 0;                     /* clk26m */

	default:
		return 0;
	}
}

static void apu_mux_set_parent(struct chopin_apu_pwr *p, enum apu_mux_id id,
			       u8 parent_idx, bool ungate)
{
	const struct apu_mux_desc *m = &apu_muxes[id];
	u32 val;

	/* Atomic CLR/SET so sibling muxes in the same CLK_CFG_* register are never touched */
	writel((0xfU << m->shift) | (ungate ? BIT(m->pdn_bit) : 0),
	       p->topckgen + m->clr);
	if (parent_idx)
		writel(((u32)(parent_idx & 0xfU) << m->shift),
		       p->topckgen + m->set);
	writel(BIT(m->upd_bit), p->topckgen + CLK_CFG_UPDATE);
	readl_poll_timeout_atomic(p->topckgen + CLK_CFG_UPDATE, val,
				  !(val & BIT(m->upd_bit)), 1, 1000);
}

static void apu_mux_gate(struct chopin_apu_pwr *p, enum apu_mux_id id)
{
	const struct apu_mux_desc *m = &apu_muxes[id];

	writel(BIT(m->pdn_bit), p->topckgen + m->set);
	p->cur_freq_khz[id] = 0;
}

static void apu_mux_set_khz(struct chopin_apu_pwr *p, enum apu_mux_id id, u32 khz)
{
	u8 idx = apu_freq_to_mux_idx(id, khz);

	apu_mux_set_parent(p, id, idx, true);
	p->cur_freq_khz[id] = khz;
}

static void apu_apupll_disable(struct chopin_apu_pwr *p)
{
	u32 val;

	if (!p->apupll_on)
		return;

	val = readl(p->apmixed + APUPLL_CON0);
	writel(val & ~PLL_EN, p->apmixed + APUPLL_CON0);
	val = readl(p->apmixed + APUPLL_CON3);
	writel(val | PLL_ISO_EN, p->apmixed + APUPLL_CON3);
	val = readl(p->apmixed + APUPLL_CON3);
	writel(val & ~PLL_PWR_ON, p->apmixed + APUPLL_CON3);

	p->apupll_on = false;
	p->cur_apupll_khz = 0;
}

/* Program APMIXEDSYS APUPLL so TOP_APUPLL_CK (= apupll / 2) equals target_khz */
static void apu_apupll_set_khz(struct chopin_apu_pwr *p, u32 target_khz)
{
	u64 pll_khz = (u64)target_khz * 2ULL; /* TOP_APUPLL_CK = apupll / 2 */
	u32 pd = 0, pcw, con1, con3;

	while (pd < 4 && (pll_khz << pd) < 1500000ULL)
		pd++;

	/* pcw = vco_khz * 2^14 / 26000 */
	pcw = (u32)div_u64((pll_khz << (pd + 14)), 26000U);
	con1 = ((pd & 0x7U) << 24) | (pcw & 0x3fffffU);

	if (!p->apupll_on) {
		con3 = readl(p->apmixed + APUPLL_CON3);
		writel(con3 | PLL_PWR_ON, p->apmixed + APUPLL_CON3);
		udelay(2);
		writel((con3 | PLL_PWR_ON) & ~PLL_ISO_EN, p->apmixed + APUPLL_CON3);
		udelay(2);
		writel(con1, p->apmixed + APUPLL_CON1);
		writel(readl(p->apmixed + APUPLL_CON0) | PLL_EN,
		       p->apmixed + APUPLL_CON0);
		udelay(25);
		p->apupll_on = true;
	} else if (p->cur_apupll_khz != target_khz) {
		writel(con1 | PLL_PCW_CHG, p->apmixed + APUPLL_CON1);
		udelay(25);
	}
	p->cur_apupll_khz = target_khz;
}

static void apu_set_mdla_khz(struct chopin_apu_pwr *p, u32 target_khz)
{
	/* Switch DSP6 to safe intermediate non-APUPLL clock before changing APUPLL */
	apu_mux_set_parent(p, MUX_DSP6, 3 /* mainpll_d4_d2 = 273MHz */, true);
	apu_apupll_set_khz(p, target_khz);
	/* Switch DSP6 to apupll_ck (parent index 15) */
	apu_mux_set_parent(p, MUX_DSP6, 15, true);
	p->cur_freq_khz[MUX_DSP6] = target_khz;
}

/* ---------- RPC & SPM Hardware Helpers ---------- */

static int apu_rpc_fifo_wait(struct chopin_apu_pwr *p)
{
	u32 val;

	return readl_poll_timeout_atomic(p->rpc + APU_RPC_TOP_CON, val,
					 !(val & BIT(31)), 10, 5000);
}

static int apu_rpc_poll_rdy(struct chopin_apu_pwr *p, int domain_idx, bool on)
{
	u32 val;
	int ret;

	ret = readl_poll_timeout_atomic(p->rpc + APU_RPC_INTF_PWR_RDY, val,
					on ? !!(val & BIT(domain_idx))
					   : !(val & BIT(domain_idx)),
					10, 5000);
	if (ret) {
		p->err_cnt++;
		dev_err(p->dev, "RPC timeout dom=%d on=%d rdy=0x%x spm_wake=0x%x other_pwr=0x%x\n",
			domain_idx, on, val,
			readl(p->spm + SPM_CROSS_WAKE_M01_REQ),
			readl(p->spm + SPM_OTHER_PWR_STATUS));
	}
	return ret;
}

static int apu_rpc_ctrl_domain(struct chopin_apu_pwr *p, int domain_idx, bool on)
{
	int retry, ret = 0;

	for (retry = 0; retry < 3; retry++) {
		apu_rpc_fifo_wait(p);
		writel(on ? ((u32)domain_idx | BIT(4)) : (u32)domain_idx,
		       p->rpc + APU_RPC_SW_FIFO_WE);
		ret = apu_rpc_poll_rdy(p, domain_idx, on);
		if (!ret)
			return 0;
	}
	return ret;
}

static void apu_rpc_hw_init_locked(struct chopin_apu_pwr *p)
{
	u32 rdy_before, rdy_after;

	/* Enable VCORE & CONN clocks so RPC registers are accessible */
	apu_mux_set_khz(p, MUX_IPU_IF, 273000);
	apu_mux_set_khz(p, MUX_DSP, 208000);
	apu_mux_set_khz(p, MUX_DSP7, 208000);

	rdy_before = readl(p->rpc + APU_RPC_INTF_PWR_RDY);

	/* Memory PD default sw_type configuration (verified from 4.14 hal_config_power.c) */
	writel(0xff, p->rpc + APU_RPC_SW_TYPE0);
	writel(0x07, p->rpc + APU_RPC_SW_TYPE2);
	writel(0x07, p->rpc + APU_RPC_SW_TYPE3);
	writel(0x07, p->rpc + APU_RPC_SW_TYPE4);
	writel(0x03, p->rpc + APU_RPC_SW_TYPE6);
	writel(0x03, p->rpc + APU_RPC_SW_TYPE7);

	/* Subsys MTCMOS domain force ON switch enable */
	writel(readl(p->rpc + APU_RPC_PWR_CON2) | BIT(1), p->rpc + APU_RPC_PWR_CON2);
	writel(readl(p->rpc + APU_RPC_PWR_CON3) | BIT(1), p->rpc + APU_RPC_PWR_CON3);
	writel(readl(p->rpc + APU_RPC_PWR_CON4) | BIT(1), p->rpc + APU_RPC_PWR_CON4);
	writel(readl(p->rpc + APU_RPC_PWR_CON6) | BIT(1), p->rpc + APU_RPC_PWR_CON6);
	writel(readl(p->rpc + APU_RPC_PWR_CON7) | BIT(1), p->rpc + APU_RPC_PWR_CON7);

	/* Mask RPC IRQ and bypass WFI */
	writel(readl(p->rpc + APU_RPC_TOP_SEL) | 0x9eU | BIT(10),
	       p->rpc + APU_RPC_TOP_SEL);
	udelay(100);

	/*
	 * CAUTION (from MTK DE): NEVER request sleep twice when APU TOP is
	 * already asleep (rdy bit 0 == 0). Only issue initial sleep request if
	 * APU TOP booted awake.
	 */
	if (rdy_before & BIT(0)) {
		writel(readl(p->spm + SPM_CROSS_WAKE_M01_REQ) & ~SPM_APMCU_WAKEUP_APU,
		       p->spm + SPM_CROSS_WAKE_M01_REQ);
		writel(readl(p->rpc + APU_RPC_TOP_CON) | BIT(0),
		       p->rpc + APU_RPC_TOP_CON);
		if (apu_rpc_poll_rdy(p, 0, false)) {
			/* Keep the bootstrap clocks until shutdown is acknowledged. */
			p->sleep_pending = true;
			return;
		}
	}
	rdy_after = readl(p->rpc + APU_RPC_INTF_PWR_RDY);

	/* Drop clocks to idle */
	apu_mux_set_khz(p, MUX_IPU_IF, 26000);
	apu_mux_gate(p, MUX_DSP);
	apu_mux_gate(p, MUX_DSP7);

	/* Initial clean buck cycle so isolation & rails start in known OFF state */
	apu_buck_on_locked(p);
	udelay(100);
	apu_buck_off_locked(p);

	dev_info(p->dev, "APU RPC hw_init done (rdy 0x%x -> 0x%x, pmic=%s)\n",
		 rdy_before, rdy_after,
		 p->pmic ? (p->is_mt6359p ? "mt6359p" : "mt6359") : "none");
}

static int apu_top_power_off_locked(struct chopin_apu_pwr *p);

static int apu_top_power_on_locked(struct chopin_apu_pwr *p)
{
	u32 val;
	int i, ret;

	/* Retry an unacknowledged shutdown before reusing any TOP state. */
	if (p->sleep_pending) {
		ret = apu_top_power_off_locked(p);
		if (ret)
			return ret;
	}
	if (p->top_on)
		return 0;

	ret = apu_buck_on_locked(p);
	if (ret) {
		apu_buck_off_locked(p);
		return ret;
	}

	/* Enable CONN + IOMMU + VCORE clock sources */
	apu_mux_set_khz(p, MUX_DSP, 208000);
	apu_mux_set_khz(p, MUX_DSP7, 208000);
	apu_mux_set_khz(p, MUX_IPU_IF, 273000);

	/* Wake APU TOP via SPM */
	writel(readl(p->spm + SPM_BUCK_ISOLATION) & ~SPM_APU_BUCK_ISO_MASK,
	       p->spm + SPM_BUCK_ISOLATION);
	writel(readl(p->spm + SPM_CROSS_WAKE_M01_REQ) | SPM_APMCU_WAKEUP_APU,
	       p->spm + SPM_CROSS_WAKE_M01_REQ);

	ret = readl_poll_timeout_atomic(p->spm + SPM_OTHER_PWR_STATUS, val,
					!!(val & SPM_VPU_PWR_STA_BIT), 10, 5000);
	if (ret) {
		p->err_cnt++;
		dev_err(p->dev, "SPM VPU wakeup timeout! other_pwr=0x%x wake=0x%x\n",
			val, readl(p->spm + SPM_CROSS_WAKE_M01_REQ));
		goto rollback;
	}

	ret = apu_rpc_poll_rdy(p, 0, true);
	if (ret)
		goto rollback;

	/* Ungate APU_VCORE and APU_CONN clock gates (active-low CLR) */
	writel(APU_VCORE_CG_MASK, p->vcore + CG_CLR);
	writel(APU_CONN_CG_MASK, p->conn + CG_CLR);
	mb();

	p->top_on = true;
	p->pwr_on_cnt++;

	/*
	 * Invoke registered subsystem power-on callbacks in strict dependency
	 * order: IOMMU (0) -> REVISOR (1) -> MNOC (2) -> DEVAPC (3).
	 */
	for (i = 0; i < APUSYS_POWER_CALLBACK_USER_NUM; i++) {
		if (p->cbs[i].on)
			p->cbs[i].on(NULL);
	}

	return 0;

rollback:
	p->sleep_pending = true;
	apu_top_power_off_locked(p);
	return ret;
}

static int apu_top_power_off_locked(struct chopin_apu_pwr *p)
{
	u32 val;
	int i, ret = 0;

	if (!p->top_on && !p->sleep_pending)
		return 0;

	/* Callbacks run once, only after a completed wake. */
	if (!p->sleep_pending) {
		for (i = APUSYS_POWER_CALLBACK_USER_NUM - 1; i >= 0; i--) {
			if (p->cbs[i].off)
				p->cbs[i].off(NULL);
		}
		p->sleep_pending = true;
	}

	/* 4.14 hal_config_power.c: inner dummy CGs are NOT gated before RPC sleep */

	/* Clear SPM wakeup request */
	writel(readl(p->spm + SPM_CROSS_WAKE_M01_REQ) & ~SPM_APMCU_WAKEUP_APU,
	       p->spm + SPM_CROSS_WAKE_M01_REQ);
	ret = readl_poll_timeout_atomic(p->spm + SPM_CROSS_WAKE_M01_REQ, val,
					!(val & SPM_APMCU_WAKEUP_APU), 10, 5000);
	if (ret)
		return ret;

	/* Mask RPC IRQ, bypass WFI, and request sleep (only if currently awake) */
	writel(readl(p->rpc + APU_RPC_TOP_SEL) | 0x9eU, p->rpc + APU_RPC_TOP_SEL);
	if (readl(p->rpc + APU_RPC_INTF_PWR_RDY) & BIT(0)) {
		writel(readl(p->rpc + APU_RPC_TOP_CON) | BIT(0),
		       p->rpc + APU_RPC_TOP_CON);
		ret = apu_rpc_poll_rdy(p, 0, false);
		if (ret)
			return ret;
	}
	ret = readl_poll_timeout_atomic(p->spm + SPM_OTHER_PWR_STATUS, val,
					!(val & SPM_VPU_PWR_STA_BIT), 10, 5000);
	if (ret)
		return ret;

	/* Drop TOP clocks and ensure APUPLL is off */
	if (p->mdla_clk_on) {
		apu_mux_set_parent(p, MUX_DSP6, 3, true);
		apu_mux_gate(p, MUX_DSP6);
		p->mdla_clk_on = false;
	}
	apu_apupll_disable(p);
	apu_mux_set_khz(p, MUX_IPU_IF, 26000);
	apu_mux_set_khz(p, MUX_DSP, 208000);
	apu_mux_set_khz(p, MUX_DSP7, 208000);
	apu_mux_gate(p, MUX_DSP);
	apu_mux_gate(p, MUX_DSP7);

	if (p->top_on)
		p->pwr_off_cnt++;
	p->top_on = false;
	p->sleep_pending = false;

	apu_buck_off_locked(p);
	return ret;
}

static u8 apu_effective_opp(struct chopin_apu_pwr *p, int user)
{
	return max(READ_ONCE(p->user_opp[user]),
		   READ_ONCE(p->cooling[user >= MDLA0].ceiling));
}

static void apu_apply_dvfs_locked(struct chopin_apu_pwr *p)
{
	u8 min_vpu_opp = APU_NUM_OPPS - 1;
	u8 min_mdla_opp = APU_NUM_OPPS - 1;
	u8 min_all_opp = APU_NUM_OPPS - 1;
	u32 target_vvpu_uv = VVPU_DEF_UV;
	u32 target_vmdla_uv = VMDLA_DEF_UV;
	u32 target_conn_khz, target_iommu_khz, target_ipuif_khz;
	u32 target_mdla_khz;
	int i;

	if (!p->top_on || p->sleep_pending)
		return;

	for (i = VPU0; i <= VPU2; i++) {
		if (p->user_ref[i] > 0)
			min_vpu_opp = min(min_vpu_opp, apu_effective_opp(p, i));
	}
	for (i = MDLA0; i <= MDLA1; i++) {
		if (p->user_ref[i] > 0)
			min_mdla_opp = min(min_mdla_opp, apu_effective_opp(p, i));
	}
	min_all_opp = min(min_vpu_opp, min_mdla_opp);
	/* Keep EDMA/REVISER running crisply at least at OPP 3 (458MHz CONN/IOMMU) */
	if ((p->user_ref[EDMA] > 0 || p->user_ref[EDMA2] > 0 ||
	     p->user_ref[REVISER] > 0) && min_all_opp > 3)
		min_all_opp = 3;

	target_vvpu_uv = mt6893_opps[min_all_opp].vpu_uv;
	if (p->user_ref[MDLA0] > 0 || p->user_ref[MDLA1] > 0)
		target_vmdla_uv = mt6893_opps[min_mdla_opp].mdla_uv;

	target_conn_khz  = mt6893_opps[min_all_opp].conn_khz;
	target_iommu_khz = mt6893_opps[min_all_opp].iommu_khz;
	target_ipuif_khz = mt6893_opps[min_all_opp].ipuif_khz;
	target_mdla_khz  = mt6893_opps[min_mdla_opp].mdla_khz;

	/* Raise voltages BEFORE raising frequencies */
	if (target_vvpu_uv > p->cur_vvpu_uv || target_vmdla_uv > p->cur_vmdla_uv)
		apu_set_voltages_locked(p, max(target_vvpu_uv, p->cur_vvpu_uv),
					max(target_vmdla_uv, p->cur_vmdla_uv));

	apu_mux_set_khz(p, MUX_DSP, target_conn_khz);
	apu_mux_set_khz(p, MUX_DSP7, target_iommu_khz);
	apu_mux_set_khz(p, MUX_IPU_IF, target_ipuif_khz);

	for (i = 0; i < 3; i++) {
		if (p->user_ref[VPU0 + i] > 0)
			apu_mux_set_khz(p, MUX_DSP1 + i,
					mt6893_opps[apu_effective_opp(p, VPU0 + i)].vpu_khz);
	}
	if (p->user_ref[MDLA0] > 0 || p->user_ref[MDLA1] > 0) {
		apu_set_mdla_khz(p, target_mdla_khz);
		p->mdla_clk_on = true;
	}

	/* Lower voltages AFTER lowering frequencies */
	apu_set_voltages_locked(p, target_vvpu_uv, target_vmdla_uv);
}

static int apu_user_domain_idx(enum DVFS_USER user)
{
	switch (user) {
	case VPU0:  return 2;
	case VPU1:  return 3;
	case VPU2:  return 4;
	case MDLA0: return 6;
	case MDLA1: return 7;
	case EDMA:
	case EDMA2:
	case REVISER:
		return 0;
	default:
		return -EINVAL;
	}
}

/* ---------- Public APUSYS Power API (called by VPU/MDLA/EDMA/Reviser/MNOC/IOMMU) ---------- */

bool chopin_apu_power_is_top_on(void)
{
	return g_pwr && READ_ONCE(g_pwr->top_on);
}

int apu_power_device_register(enum DVFS_USER user, struct platform_device *pdev)
{
	if (!g_pwr || (unsigned int)user >= APUSYS_POWER_USER_NUM)
		return 0;
	mutex_lock(&g_pwr->lock);
	g_pwr->user_pdev[user] = pdev;
	mutex_unlock(&g_pwr->lock);
	return 0;
}

void apu_power_device_unregister(enum DVFS_USER user)
{
	if (!g_pwr || (unsigned int)user >= APUSYS_POWER_USER_NUM)
		return;
	mutex_lock(&g_pwr->lock);
	g_pwr->user_pdev[user] = NULL;
	mutex_unlock(&g_pwr->lock);
}

int apu_power_callback_device_register(enum POWER_CALLBACK_USER user,
				       void (*power_on_callback)(void *para),
				       void (*power_off_callback)(void *para))
{
	if (!apusys_power_check())
		return -EPROBE_DEFER;
	if ((unsigned int)user >= APUSYS_POWER_CALLBACK_USER_NUM)
		return -EINVAL;

	mutex_lock(&g_pwr->lock);
	g_pwr->cbs[user].on = power_on_callback;
	g_pwr->cbs[user].off = power_off_callback;
	/* If APU TOP is already on when a callback registers, invoke it now */
	if (g_pwr->top_on && !g_pwr->sleep_pending && power_on_callback)
		power_on_callback(NULL);
	mutex_unlock(&g_pwr->lock);
	return 0;
}

void apu_power_callback_device_unregister(enum POWER_CALLBACK_USER user)
{
	if (!g_pwr || (unsigned int)user >= APUSYS_POWER_CALLBACK_USER_NUM)
		return;
	mutex_lock(&g_pwr->lock);
	g_pwr->cbs[user].on = NULL;
	g_pwr->cbs[user].off = NULL;
	mutex_unlock(&g_pwr->lock);
}

int apu_device_power_on(enum DVFS_USER user)
{
	struct chopin_apu_pwr *p = g_pwr;
	int dom, ret = 0;

	if (!p || !p->initialized)
		return -ENODEV;
	dom = apu_user_domain_idx(user);
	if (dom < 0)
		return -EINVAL;

	mutex_lock(&p->lock);
	if (!p->cbs[IOMMU].on || !chopin_apu_iommu_ready()) {
		mutex_unlock(&p->lock);
		return -EPROBE_DEFER;
	}

	if (p->user_ref[user] > 0) {
		p->user_ref[user]++;
		mutex_unlock(&p->lock);
		return 0;
	}

	if (p->top_ref == 0) {
		ret = apu_top_power_on_locked(p);
		if (ret) {
			mutex_unlock(&p->lock);
			return ret;
		}
	}

	if (user < APUSYS_DVFS_USER_NUM) {
		/* Enable device clock source before RPC MTCMOS enable */
		if (user >= VPU0 && user <= VPU2) {
			apu_mux_set_khz(p, MUX_DSP1 + (user - VPU0), 273000);
		} else if (user == MDLA0 || user == MDLA1) {
			if (!p->mdla_clk_on) {
				apu_mux_set_parent(p, MUX_DSP6, 3, true);
				p->cur_freq_khz[MUX_DSP6] = 273000;
				p->mdla_clk_on = true;
			}
		}

		ret = apu_rpc_ctrl_domain(p, dom, true);
		if (ret) {
			if (user <= VPU2)
				apu_mux_gate(p, MUX_DSP1 + user - VPU0);
			else if (!p->user_ref[MDLA0] && !p->user_ref[MDLA1]) {
				apu_mux_gate(p, MUX_DSP6);
				p->mdla_clk_on = false;
			}
			if (p->top_ref == 0)
				apu_top_power_off_locked(p);
			mutex_unlock(&p->lock);
			return ret;
		}

		/* Ungate core internal CGs */
		if (user >= VPU0 && user <= VPU2)
			writel(APU_VPU_CG_MASK, p->vpu[user - VPU0] + VPU_CG_CLR);
		else if (user == MDLA0 || user == MDLA1)
			writel(APU_MDLA_CG_MASK, p->mdla[user - MDLA0] + CG_CLR);
		mb();
	}

	p->user_ref[user] = 1;
	p->top_ref++;
	apu_apply_dvfs_locked(p);

	mutex_unlock(&p->lock);
	return 0;
}

int apu_device_power_off(enum DVFS_USER user)
{
	struct chopin_apu_pwr *p = g_pwr;
	int dom, ret = 0;

	if (!p || !p->initialized)
		return 0;
	dom = apu_user_domain_idx(user);
	if (dom < 0)
		return -EINVAL;

	mutex_lock(&p->lock);

	if (p->user_ref[user] <= 0) {
		if (!p->top_ref && p->sleep_pending)
			ret = apu_top_power_off_locked(p);
		mutex_unlock(&p->lock);
		return ret;
	}
	if (--p->user_ref[user] > 0) {
		mutex_unlock(&p->lock);
		return 0;
	}

	if (user < APUSYS_DVFS_USER_NUM) {
		/* 4.14 hal_config_power.c: inner dummy CGs are NOT gated before RPC off */

		/* Power off core MTCMOS via RPC */
		ret = apu_rpc_ctrl_domain(p, dom, false);
		if (ret) {
			p->user_ref[user]++;
			mutex_unlock(&p->lock);
			return ret;
		}

		/* Return core clock source to default and gate */
		if (user >= VPU0 && user <= VPU2) {
			apu_mux_set_khz(p, MUX_DSP1 + (user - VPU0), 273000);
			apu_mux_gate(p, MUX_DSP1 + (user - VPU0));
		} else if (user == MDLA0 || user == MDLA1) {
			if (p->user_ref[MDLA0] == 0 && p->user_ref[MDLA1] == 0) {
				apu_mux_set_parent(p, MUX_DSP6, 3, true);
				apu_mux_gate(p, MUX_DSP6);
				apu_apupll_disable(p);
				p->mdla_clk_on = false;
			}
		}
	}

	if (p->top_ref > 0)
		p->top_ref--;

	if (p->top_ref == 0)
		ret = apu_top_power_off_locked(p);
	else
		apu_apply_dvfs_locked(p);

	mutex_unlock(&p->lock);
	return ret;
}

int apu_device_power_suspend(enum DVFS_USER user, int suspend)
{
	return apu_device_power_off(user);
}

void apu_device_set_opp(enum DVFS_USER user, uint8_t opp)
{
	struct chopin_apu_pwr *p = g_pwr;

	if (!p || (unsigned int)user >= APUSYS_DVFS_USER_NUM)
		return;
	if (opp >= APU_NUM_OPPS)
		opp = APU_NUM_OPPS - 1;

	mutex_lock(&p->lock);
	WRITE_ONCE(p->user_opp[user], opp);
	if (p->top_on && p->user_ref[user] > 0)
		apu_apply_dvfs_locked(p);
	mutex_unlock(&p->lock);
}

bool apu_get_power_on_status(enum DVFS_USER user)
{
	if (!g_pwr || (unsigned int)user >= APUSYS_POWER_USER_NUM)
		return false;
	return READ_ONCE(g_pwr->user_ref[user]) > 0;
}

uint8_t apusys_boost_value_to_opp(enum DVFS_USER user, uint8_t boost_value)
{
	if (boost_value >= 95) return 0;
	if (boost_value >= 85) return 1;
	if (boost_value >= 70) return 2;
	if (boost_value >= 55) return 3;
	if (boost_value >= 35) return 4;
	return 5;
}

int apusys_opp_to_boost_value(enum DVFS_USER user, uint8_t opp)
{
	static const int tbl[APU_NUM_OPPS] = { 100, 90, 75, 60, 40, 20 };

	if (opp >= APU_NUM_OPPS)
		opp = APU_NUM_OPPS - 1;
	return tbl[opp];
}

enum DVFS_FREQ apusys_opp_to_freq(enum DVFS_USER user, uint8_t opp)
{
	if (opp >= APU_NUM_OPPS)
		opp = APU_NUM_OPPS - 1;
	if (user == MDLA0 || user == MDLA1)
		return (enum DVFS_FREQ)mt6893_opps[opp].mdla_khz;
	return (enum DVFS_FREQ)mt6893_opps[opp].vpu_khz;
}

uint8_t apusys_freq_to_opp(enum DVFS_VOLTAGE_DOMAIN buck_domain, uint32_t freq)
{
	u8 opp;
	bool is_mdla = (buck_domain == V_MDLA0 || buck_domain == V_MDLA1);

	for (opp = 0; opp < APU_NUM_OPPS; opp++) {
		u32 f = is_mdla ? mt6893_opps[opp].mdla_khz
				: mt6893_opps[opp].vpu_khz;
		if (freq >= f)
			return opp;
	}
	return APU_NUM_OPPS - 1;
}

static int apu_get_max_state(struct thermal_cooling_device *cdev, unsigned long *state)
{
	*state = APU_NUM_OPPS - 1;
	return 0;
}

static int apu_get_cur_state(struct thermal_cooling_device *cdev, unsigned long *state)
{
	struct apu_cooling *cooling = cdev->devdata;

	*state = READ_ONCE(cooling->ceiling);
	return 0;
}

static int apu_set_cur_state(struct thermal_cooling_device *cdev, unsigned long state)
{
	struct apu_cooling *cooling = cdev->devdata;
	struct chopin_apu_pwr *p = cooling->pwr;

	if (state >= APU_NUM_OPPS)
		return -EINVAL;
	mutex_lock(&p->lock);
	WRITE_ONCE(cooling->ceiling, state);
	if (p->top_ref)
		apu_apply_dvfs_locked(p);
	mutex_unlock(&p->lock);
	return 0;
}

static const struct thermal_cooling_device_ops apu_cooling_ops = {
	.get_max_state = apu_get_max_state,
	.get_cur_state = apu_get_cur_state,
	.set_cur_state = apu_set_cur_state,
};

int8_t apusys_get_ceiling_opp(enum DVFS_USER user)
{
	if (!g_pwr || (unsigned int)user >= APUSYS_DVFS_USER_NUM)
		return 0;
	return READ_ONCE(g_pwr->cooling[user >= MDLA0].ceiling);
}

int8_t apusys_get_opp(enum DVFS_USER user)
{
	if (!g_pwr || (unsigned int)user >= APUSYS_DVFS_USER_NUM)
		return APU_NUM_OPPS - 1;
	return apu_effective_opp(g_pwr, user);
}

bool apusys_power_check(void)
{
	return g_pwr && g_pwr->initialized;
}

uint64_t apu_get_power_info(int force)
{
	return 0;
}

void apu_power_on_callback(void) {}
void apu_set_vcore_boost(bool enable) {}
void apu_qos_set_vcore(int target_volt) {}
int apu_power_power_stress(int type, int device, int opp) { return 0; }
void apu_profiling(struct profiling_timestamp *profile, const char *tag) {}

void apu_power_reg_dump(void)
{
	struct chopin_apu_pwr *p = g_pwr;

	if (!p || !p->initialized)
		return;
	dev_info(p->dev, "APUPWR top_on=%d top_ref=%d buck_on=%d spm_wake=0x%x other_pwr=0x%x iso=0x%x rpc_rdy=0x%x\n",
		 p->top_on, p->top_ref, p->buck_on,
		 readl(p->spm + SPM_CROSS_WAKE_M01_REQ),
		 readl(p->spm + SPM_OTHER_PWR_STATUS),
		 readl(p->spm + SPM_BUCK_ISOLATION),
		 p->top_on ? readl(p->rpc + APU_RPC_INTF_PWR_RDY) : 0);
}

void apusys_reg_dump(void)
{
	apu_power_reg_dump();
}

/* ---------- Sysfs Diagnostic Status ---------- */

static ssize_t status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_apu_pwr *p = dev_get_drvdata(dev);
	u32 vvpu_hw = 0, vmdla_hw = 0, vsram_hw = 0;

	if (!p)
		return -ENODEV;

	mutex_lock(&p->lock);
	if (p->pmic) {
		vvpu_hw = pmic_read_rail_uv(p, MT6359_BUCK_VPROC1_DBG0, 0,
					    MT6359_BUCK_MIN_UV);
		vmdla_hw = pmic_read_rail_uv(p, MT6359_BUCK_VPROC2_DBG0, 0,
					     MT6359_BUCK_MIN_UV);
		vsram_hw = pmic_read_rail_uv(p, p->vsram_vosel1_reg, 8,
					     MT6359_SRAM_MIN_UV);
	}
	ssize_t n = sysfs_emit(buf,
		"top_on=%d top_ref=%d buck_on=%d pmic=%s on_cnt=%u off_cnt=%u err_cnt=%u\n"
		"refs: vpu=%d,%d,%d mdla=%d,%d edma=%d,%d reviser=%d\n"
		"rails_uv: vvpu=%u(hw=%u) vmdla=%u(hw=%u) vsram=%u(hw=%u)\n"
		"freq_khz: conn=%u vpu=%u,%u,%u mdla=%u(apupll=%u) iommu=%u ipuif=%u\n"
		"spm: wake=0x%x other_pwr=0x%x iso=0x%x rpc_rdy=0x%x\n",
		p->top_on, p->top_ref, p->buck_on,
		p->pmic ? (p->is_mt6359p ? "mt6359p" : "mt6359") : "none",
		p->pwr_on_cnt, p->pwr_off_cnt, p->err_cnt,
		p->user_ref[VPU0], p->user_ref[VPU1], p->user_ref[VPU2],
		p->user_ref[MDLA0], p->user_ref[MDLA1],
		p->user_ref[EDMA], p->user_ref[EDMA2], p->user_ref[REVISER],
		p->cur_vvpu_uv, vvpu_hw, p->cur_vmdla_uv, vmdla_hw,
		p->cur_vsram_uv, vsram_hw,
		p->cur_freq_khz[MUX_DSP], p->cur_freq_khz[MUX_DSP1],
		p->cur_freq_khz[MUX_DSP2], p->cur_freq_khz[MUX_DSP3],
		p->cur_freq_khz[MUX_DSP6], p->cur_apupll_khz,
		p->cur_freq_khz[MUX_DSP7], p->cur_freq_khz[MUX_IPU_IF],
		readl(p->spm + SPM_CROSS_WAKE_M01_REQ),
		readl(p->spm + SPM_OTHER_PWR_STATUS),
		readl(p->spm + SPM_BUCK_ISOLATION),
		p->top_on ? readl(p->rpc + APU_RPC_INTF_PWR_RDY) : 0);
	mutex_unlock(&p->lock);
	return n;
}
static DEVICE_ATTR_RO(status);

/* ---------- Platform Driver Probe / Remove ---------- */

static int chopin_apu_find_pmic(struct chopin_apu_pwr *p)
{
	static const char *const compats[] = {
		"xiaomi,chopin-pwrap",
		"mediatek,mt6873-pwrap",
		"mediatek,mt6885-pwrap",
	};
	struct device_node *np = NULL;
	struct platform_device *pdev;
	unsigned int hwcid = 0;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(compats); i++) {
		np = of_find_compatible_node(NULL, NULL, compats[i]);
		if (np)
			break;
	}
	if (!np) {
		dev_warn(p->dev, "pwrap node not found in DT; PMIC rail control disabled\n");
		return 0;
	}

	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev)
		return -EPROBE_DEFER;

	p->pmic = dev_get_regmap(&pdev->dev, NULL);
	if (!p->pmic) {
		put_device(&pdev->dev);
		return -EPROBE_DEFER;
	}
	p->pwrap_pdev = pdev;

	ret = regmap_read(p->pmic, MT6359P_HWCID, &hwcid);
	if (ret) {
		dev_warn(p->dev, "failed to read MT6359 HWCID: %d\n", ret);
		p->pmic = NULL;
		return 0;
	}

	p->is_mt6359p = (hwcid >= MT6359P_CHIP_VER_ID);
	if (p->is_mt6359p) {
		p->vsram_en_reg     = MT6359P_LDO_VSRAM_MD_CON0;
		p->vsram_mon_reg    = MT6359P_LDO_VSRAM_MD_MON;
		p->vsram_elr_reg    = MT6359P_LDO_VSRAM_MD_ELR;
		p->vsram_vosel1_reg = MT6359P_LDO_VSRAM_MD_VOSEL1;
	} else {
		p->vsram_en_reg     = MT6359_LDO_VSRAM_MD_CON0;
		p->vsram_mon_reg    = MT6359_LDO_VSRAM_MD_MON;
		p->vsram_elr_reg    = MT6359_LDO_VSRAM_MD_ELR;
		p->vsram_vosel1_reg = MT6359_LDO_VSRAM_MD_VOSEL1;
	}

	dev_info(p->dev, "PMIC regmap bound via %s (HWCID=0x%04x, %s)\n",
		 dev_name(&pdev->dev), hwcid,
		 p->is_mt6359p ? "MT6359P" : "MT6359");
	return 0;
}

static int chopin_apu_power_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct chopin_apu_pwr *p;
	int i, ret;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	p->dev = dev;
	mutex_init(&p->lock);
	for (i = 0; i < APUSYS_DVFS_USER_NUM; i++)
		p->user_opp[i] = 2; /* Default active OPP 2 (~700-728MHz @ 750mV) */

	ret = chopin_apu_find_pmic(p);
	if (ret)
		return ret;

	/* Map DT reg resources (rpc, pcu, vcore) with physical fallbacks */
	p->rpc      = devm_ioremap(dev, APU_RPC_PA, 0x1000);
	p->pcu      = devm_ioremap(dev, APU_PCU_PA, 0x1000);
	p->vcore    = devm_ioremap(dev, APU_VCORE_PA, 0x1000);
	p->spm      = devm_ioremap(dev, SPM_PA, 0x1000);
	p->topckgen = devm_ioremap(dev, TOPCKGEN_PA, 0x1000);
	p->apmixed  = devm_ioremap(dev, APMIXED_PA, 0x1000);
	p->conn     = devm_ioremap(dev, APU_CONN_PA, 0x1000);
	p->vpu[0]   = devm_ioremap(dev, APU_VPU0_PA, 0x1000);
	p->vpu[1]   = devm_ioremap(dev, APU_VPU1_PA, 0x1000);
	p->vpu[2]   = devm_ioremap(dev, APU_VPU2_PA, 0x1000);
	p->mdla[0]  = devm_ioremap(dev, APU_MDLA0_PA, 0x1000);
	p->mdla[1]  = devm_ioremap(dev, APU_MDLA1_PA, 0x1000);

	if (!p->rpc || !p->pcu || !p->vcore || !p->spm || !p->topckgen ||
	    !p->apmixed || !p->conn || !p->vpu[0] || !p->vpu[1] ||
	    !p->vpu[2] || !p->mdla[0] || !p->mdla[1]) {
		if (p->pwrap_pdev)
			put_device(&p->pwrap_pdev->dev);
		return -ENOMEM;
	}

	for (i = 0; i < ARRAY_SIZE(p->cooling); i++) {
		struct thermal_cooling_device *cdev;

		p->cooling[i].pwr = p;
		cdev = devm_thermal_of_cooling_device_register(dev, NULL,
				i ? "apu-mdla" : "apu-vpu", &p->cooling[i], &apu_cooling_ops);
		if (IS_ERR(cdev)) {
			if (p->pwrap_pdev)
				put_device(&p->pwrap_pdev->dev);
			return PTR_ERR(cdev);
		}
	}

	mutex_lock(&p->lock);
	apu_rpc_hw_init_locked(p);
	p->initialized = true;
	g_pwr = p;
	mutex_unlock(&p->lock);

	platform_set_drvdata(pdev, p);
	device_create_file(dev, &dev_attr_status);

	dev_info(dev, "chopin MT6893 APUSYS real power controller ready\n");
	return 0;
}

static void chopin_apu_power_remove(struct platform_device *pdev)
{
	struct chopin_apu_pwr *p = platform_get_drvdata(pdev);

	device_remove_file(&pdev->dev, &dev_attr_status);
	if (p) {
		mutex_lock(&p->lock);
		if (p->top_on || p->sleep_pending)
			apu_top_power_off_locked(p);
		else if (p->buck_on)
			apu_buck_off_locked(p);
		p->initialized = false;
		g_pwr = NULL;
		mutex_unlock(&p->lock);
		if (p->pwrap_pdev)
			put_device(&p->pwrap_pdev->dev);
	}
}

static const struct of_device_id chopin_apu_power_of_match[] = {
	{ .compatible = "mediatek,apusys_power" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, chopin_apu_power_of_match);

static struct platform_driver chopin_apu_power_driver = {
	.probe = chopin_apu_power_probe,
	.remove = chopin_apu_power_remove,
	.driver = {
		.name = "chopin_apusys_power",
		.of_match_table = chopin_apu_power_of_match,
	},
};

int chopin_apu_power_init(void)
{
	return platform_driver_register(&chopin_apu_power_driver);
}

void chopin_apu_power_exit(void)
{
	platform_driver_unregister(&chopin_apu_power_driver);
}
