// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6893 (chopin) Low-Power Management (LPM / SPM) + retained WFI fallback.
 *
 * Aligns 6.18 s2idle deep sleep with stock 4.14 mtk_lpm_platform + mt6885_logger:
 *  - Configures BL31/TF-A via MTK_SIP_MTK_LPM_CONTROL (0xC2000507):
 *      * irq-remain list (all 18 DT level/edge IRQs)
 *      * resource-ctrl (syspll, infra, dram_s0, dram_s1, bus26m)
 *      * constraints (rc_bus26m, rc_dram, rc_syspll)
 *  - Logs SPM wakeup reason (r12), sleep duration (32 kHz), 26 MHz off duration,
 *    and resource-request blockers (SRC_REQ_STA_0..4 / SPM_SRC_REQ) on resume.
 */
#include <linux/arm-smccc.h>
#include <linux/cpuidle.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/irq.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/power_supply.h>
#include <linux/thermal.h>
#include <asm/barrier.h>
#include <asm/cpuidle.h>
#include <asm/cpufeature.h>
#include <asm/sysreg.h>

#define MTK_SIP_MTK_LPM_CONTROL		0xC2000507UL
#define MT_LPM_SMC_MAGIC		0xDA000000UL
#define MT_LPM_SMC_ACT_SET		BIT(0)
#define MT_LPM_SMC_ACT_CLR		BIT(1)
#define MT_LPM_SMC_ACT_GET		BIT(2)
#define MT_LPM_SMC_ACT_PUSH		BIT(3)
#define MT_LPM_SMC_ACT_SUBMIT		BIT(5)

#define MT_LPM_SMC_USER_CPU_PM(uid)	(MT_LPM_SMC_MAGIC | (0UL << 16) | ((uid) & 0xffff))
#define MT_LPM_SMC_USER_SPM_DBG(uid)	(MT_LPM_SMC_MAGIC | (1UL << 16) | ((uid) & 0xffff))
#define MT_LPM_SMC_USER_CPU_PM_LP(uid)	(MT_LPM_SMC_MAGIC | (3UL << 16) | ((uid) & 0xffff))

#define CPU_PM_IRQ_REMAIN_LIST_ALLOC	2
#define CPU_PM_IRQ_REMAIN_IRQ_ADD	3
#define CPU_PM_IRQ_REMAIN_IRQ_SUBMIT	4

#define CPU_PM_LP_IRQS_REMAIN_ALLOC	1
#define CPU_PM_LP_IRQS_REMAIN_CTRL	2
#define CPU_PM_LP_IRQS_REMAIN_IRQ	3
#define CPU_PM_LP_IRQS_REMAIN_CAT	4
#define CPU_PM_LP_IRQS_REMAIN_SRC	5

#define SPM_DBG_COND_BLOCK		8
#define SPM_DBG_BLOCK_DETAIL		10
#define SPM_DBG_DOE_RESOURCE_CTRL	17
#define SPM_DBG_DOE_RC			18

#define SPM_BASE_PA			0x10006000UL
#define INFRACFG_AO_PA			0x10001000UL
#define APMIXED_BASE_PA			0x1000c000UL
#define AUXADC_BASE_PA			0x11001000UL
#define MDPSYS_BASE_PA			0x1f000000UL
#define MDP_CG_CLR1			0x118
#define MDP_CG_CLR1_INIT		0x1112U
#define INFRA_CG0_SET			0x080
#define INFRA_CG0_CLR			0x084
#define INFRA_CG0_STA			0x090
#define INFRA_CG1_SET			0x088
#define INFRA_CG1_CLR			0x08c
#define INFRA_CG2_SET			0x0a4
#define INFRA_CG3_SET			0x0c0
#define INFRA_CG0_GCE2_BIT		BIT(9)
#define INFRA_CG1_AUXADC_BIT		BIT(10)
/* Stock 4.14 clk-mt6885.c INFRA_CG0 (PWM 15..21, UART2/3 24..25) + unused UART1 (23) */
#define CHOPIN_UNUSED_CG0_MASK		0x03af8000U
/* Stock 4.14 clk-mt6885.c INFRA_CG1 (CPUM 11) + unused LK-leftover TRNG (9), MSDC1 (16) */
#define CHOPIN_UNUSED_CG1_MASK		(BIT(9) | BIT(11) | BIT(16))
#define CHOPIN_UNUSED_CG2_MASK		(BIT(9) | BIT(10) | BIT(25))
#define CHOPIN_UNUSED_CG3_MASK		(BIT(30) | BIT(31))

/* Stock 4.14 clk-mt6885-pg.c MDP MTCMOS & INFRA bus-protect registers */
#define SPM_POWERON_CONFIG_EN		0x000
#define SPM_PROJECT_CODE		0xb16U
#define SPM_PWR_STATUS			0x16c
#define SPM_PWR_STATUS_2ND		0x170
#define SPM_MDP_PWR_CON			0x34c
#define SPM_PWR_RST_B			BIT(0)
#define SPM_PWR_ISO			BIT(1)
#define SPM_PWR_ON			BIT(2)
#define SPM_PWR_ON_2ND			BIT(3)
#define SPM_PWR_CLK_DIS			BIT(4)
#define MDP_SRAM_PDN			BIT(8)
#define MDP_SRAM_PDN_ACK		BIT(12)
#define MDP_PWR_STA_MASK		BIT(19)
/* All MM domains that depend on MMPLL/TVDPLL: ISP/ISP2/IPE/VDE/VDE2/VEN/VEN_CORE1/MDP/DIS/CAM */
#define MM_ACTIVE_MTCMOS_MASK		(BIT(12) | BIT(13) | BIT(14) | BIT(15) | \
					 BIT(16) | BIT(17) | BIT(18) | BIT(19) | \
					 BIT(20) | BIT(23))
#define MM_NON_MDP_MTCMOS_MASK		(MM_ACTIVE_MTCMOS_MASK & ~MDP_PWR_STA_MASK)

#define INFRA_PROT_EN			0x220
#define INFRA_PROT_SET			0x2a0
#define INFRA_PROT_CLR			0x2a4
#define INFRA_PROT_STA1			0x228
#define INFRA_PROT_MM			0x2d0
#define INFRA_PROT_MM_SET		0x2d4
#define INFRA_PROT_MM_CLR		0x2d8
#define INFRA_PROT_MM_STA1		0x2ec
#define INFRA_PROT_MM2			0xdc8
#define INFRA_PROT_MM2_SET		0xdcc
#define INFRA_PROT_MM2_CLR		0xdd0
#define INFRA_PROT_MM2_STA1		0xdd8
#define INFRA_PROT_SUB			0xbb4
#define INFRA_PROT_SUB_SET		0xbb8
#define INFRA_PROT_SUB_CLR		0xbbc
#define INFRA_PROT_SUB_STA1		0xbc4

#define MDP_PROT_STEP1_0_MASK		BIT(10)
#define MDP_PROT_STEP1_1_MASK		(BIT(2) | BIT(4) | BIT(6) | BIT(8) | \
					 BIT(18) | BIT(22) | BIT(28) | BIT(30))
#define MDP_PROT_STEP1_2_MASK		(BIT(0) | BIT(2) | BIT(4) | BIT(6) | BIT(8))
#define MDP_PROT_STEP2_0_MASK		BIT(23)
#define MDP_PROT_STEP2_1_MASK		(BIT(3) | BIT(5) | BIT(7) | BIT(9) | \
					 BIT(19) | BIT(23) | BIT(29) | BIT(31))
#define MDP_PROT_STEP2_2_MASK		(BIT(1) | BIT(7) | BIT(9) | BIT(11))
#define MDP_PROT_STEP2_3_MASK		BIT(20)

/* APMIXEDSYS PLL registers (stock 4.14 clk-mt6885.c) */
#define APMIXED_UNIVPLL_CON0		0x308
#define APMIXED_MSDCPLL_CON0		0x350
#define APMIXED_MSDCPLL_CON3		0x35c
#define APMIXED_MMPLL_CON0		0x360
#define APMIXED_MMPLL_CON3		0x36c
#define APMIXED_TVDPLL_CON0		0x380
#define APMIXED_TVDPLL_CON3		0x38c
#define PLL_CON0_EN			BIT(0)
#define PLL_CON0_RSTB			BIT(23)
#define PLL_CON3_PWR_ON			BIT(0)
#define PLL_CON3_ISO_EN			BIT(1)

#define AUXADC_CON1			0x004
#define AUXADC_CON2			0x010
#define AUXADC_DAT0			0x014
#define AUXADC_MISC			0x094
#define AUXADC_PDN_EN			BIT(14)
#define AUXADC_RDY			BIT(12)
#define AUXADC_DAT_MASK			0x0fffU
/* MT6893 chopin uses 100K pull-up (mt6893/inc/tmp_bts.h) */
#define NTC_PULL_UP_R			100000LL
#define NTC_PULL_UP_MV			1800LL
#define AUXADC_VREF_MV			1500LL
#define SPM_SRC_REQ			0x0b8
#define PCM_REG13_DATA			0x110
#define SRC_REQ_STA_0			0x114
#define SRC_REQ_STA_1			0x118
#define SRC_REQ_STA_2			0x11c
#define SRC_REQ_STA_4			0x12c
#define SPM_WAKEUP_STA			0x138
#define SUBSYS_IDLE_STA			0x160
#define SRC_REQ_STA_3			0x168
#define SPM_CG_CHECK_STA		0x1f4
#define SPM_BK_WAKE_EVENT		0x634
#define SPM_BK_VTCXO_DUR		0x638
#define SPM_BK_PCM_TIMER		0x640
#define PCM_WDT_LATCH_SPARE_0		0x84c
#define PCM_WDT_LATCH_SPARE_1		0x850

struct chopin_lpm_irq_entry {
	u32 hwirq;
	u32 cat;
	u32 src;
};

struct chopin_ntc_zone {
	struct chopin_lpm *lpm;
	const char *name;
	u8 channel;
	struct thermal_zone_device *tzd;
};

struct chopin_lpm {
	void __iomem *spm_base;
	void __iomem *infra_base;
	void __iomem *apmixed_base;
	void __iomem *auxadc_base;
	void __iomem *mdpsys_base;
	struct mutex auxadc_lock;
	struct chopin_ntc_zone ntc[6];
	struct device *tm_dev;
	struct mutex tm_lock;
	int tm_sconfig;
	int tm_balance_mode;
	int tm_charge_control;
	int tm_temp_state;
	int tm_voice_receiver;
	int tm_screen_state;
	bool tm_psy_registered;
	int tm_board_temp_override;
	bool tm_board_temp_set;
	int tm_charger_temp_override;
	bool tm_charger_temp_set;
	char tm_boost[64];
	char tm_cpu_limits[64];
	bool mdp_suspended;
	bool gce2_gated, gce2_managed;
	u8 plls_suspended; /* bit0=MSDCPLL, bit1=TVDPLL, bit2=MMPLL */
	u32 mdp_prot_s1_0;
	u32 mdp_prot_s1_1;
	u32 mdp_prot_s1_2;
	u32 mdp_prot_s2_0;
	u32 mdp_prot_s2_1;
	u32 mdp_prot_s2_2;
	u32 mdp_prot_s2_3;
	u64 suspend_count;
	u64 spm_sleep_count;
	u64 total_sleep_32k;
	u64 total_26m_off_32k;
	u32 prev_pcm_timer;
	u32 last_r12;
	u32 last_raw_sta;
	u32 last_dbg0;
	u32 last_dbg1;
	u32 last_dur;
	u32 last_26m;
	u32 last_req0;
	u32 last_req1;
	u32 last_req4;
	u32 last_src_req;
	u32 last_idle_sta;
	u32 last_cg_sta;
	u32 last_blk_cond;
	u32 last_blk_cg[8];
	u32 irq_remain_count;
	u32 res_ctrl_count;
	u32 rc_count;
};

static struct chopin_lpm *g_lpm;

static unsigned long chopin_lpm_smc(unsigned long lp_id, unsigned long act,
				    unsigned long v1, unsigned long v2)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_MTK_LPM_CONTROL, lp_id, act, v1, v2, 0, 0, 0, &res);
	return res.a0;
}

static void chopin_lpm_parse_irq_remain(struct device_node *parent,
					struct chopin_lpm *lpm)
{
	struct chopin_lpm_irq_entry entries[64];
	struct device_node *np, *tar_np;
	const __be32 *next;
	struct property *prop;
	u32 irq_do, irqidx, cat, src;
	unsigned int idx = 0, count = 0, i;

	while ((np = of_parse_phandle(parent, "irq-remain", idx++))) {
		tar_np = of_parse_phandle(np, "target", 0);
		prop = of_find_property(np, "value", NULL);
		next = NULL;

		while (prop && tar_np && count < ARRAY_SIZE(entries)) {
			int virq;
			struct irq_data *idata;

			next = of_prop_next_u32(prop, next, &irq_do);
			if (!next)
				break;
			next = of_prop_next_u32(prop, next, &irqidx);
			if (!next)
				break;
			next = of_prop_next_u32(prop, next, &cat);
			if (!next)
				break;
			next = of_prop_next_u32(prop, next, &src);
			if (!next)
				break;

			virq = of_irq_get(tar_np, irqidx);
			if (virq <= 0) {
				pr_debug("chopin-lpm: skip unmapped irq-remain %pOF idx=%u\n",
					 tar_np, irqidx);
				continue;
			}
			idata = irq_get_irq_data(virq);
			if (!idata)
				continue;
			if (irq_do) {
				u32 irqtype = irqd_get_trigger_type(idata);

				if (irqtype)
					irq_set_irq_type(virq, irqtype);
			}
			entries[count].hwirq = idata->hwirq;
			entries[count].cat = cat;
			entries[count].src = src;
			count++;
		}
		of_node_put(tar_np);
		of_node_put(np);
	}

	if (!count)
		return;

	chopin_lpm_smc(MT_LPM_SMC_USER_CPU_PM(CPU_PM_IRQ_REMAIN_LIST_ALLOC),
		       count, 0, 0);
	chopin_lpm_smc(MT_LPM_SMC_USER_CPU_PM_LP(CPU_PM_LP_IRQS_REMAIN_ALLOC),
		       MT_LPM_SMC_ACT_SET, count, 0);
	for (i = 0; i < count; i++) {
		chopin_lpm_smc(MT_LPM_SMC_USER_CPU_PM(CPU_PM_IRQ_REMAIN_IRQ_ADD),
			       entries[i].hwirq, entries[i].cat, entries[i].src);
		chopin_lpm_smc(MT_LPM_SMC_USER_CPU_PM_LP(CPU_PM_LP_IRQS_REMAIN_IRQ),
			       MT_LPM_SMC_ACT_SET, entries[i].hwirq, 0);
		chopin_lpm_smc(MT_LPM_SMC_USER_CPU_PM_LP(CPU_PM_LP_IRQS_REMAIN_CAT),
			       MT_LPM_SMC_ACT_SET, entries[i].cat, 0);
		chopin_lpm_smc(MT_LPM_SMC_USER_CPU_PM_LP(CPU_PM_LP_IRQS_REMAIN_SRC),
			       MT_LPM_SMC_ACT_SET, entries[i].src, 0);
		chopin_lpm_smc(MT_LPM_SMC_USER_CPU_PM_LP(CPU_PM_LP_IRQS_REMAIN_CTRL),
			       MT_LPM_SMC_ACT_PUSH, 0, 0);
	}
	chopin_lpm_smc(MT_LPM_SMC_USER_CPU_PM(CPU_PM_IRQ_REMAIN_IRQ_SUBMIT),
		       0, 0, 0);
	chopin_lpm_smc(MT_LPM_SMC_USER_CPU_PM_LP(CPU_PM_LP_IRQS_REMAIN_CTRL),
		       MT_LPM_SMC_ACT_SUBMIT, 0, 0);
	lpm->irq_remain_count = count;
}

static void chopin_lpm_parse_res_rc(struct device_node *parent,
				    struct chopin_lpm *lpm)
{
	struct device_node *np;
	unsigned int idx = 0;
	u32 id = 0, val = 0;

	while ((np = of_parse_phandle(parent, "resource-ctrl", idx++))) {
		id = 0;
		val = 0;
		of_property_read_u32(np, "id", &id);
		of_property_read_u32(np, "value", &val);
		of_node_put(np);
		chopin_lpm_smc(MT_LPM_SMC_USER_SPM_DBG(SPM_DBG_DOE_RESOURCE_CTRL),
			       MT_LPM_SMC_ACT_SET, id, val);
		lpm->res_ctrl_count++;
	}

	idx = 0;
	while ((np = of_parse_phandle(parent, "constraints", idx++))) {
		id = 0;
		val = 0;
		of_property_read_u32(np, "id", &id);
		of_property_read_u32(np, "value", &val);
		of_node_put(np);
		chopin_lpm_smc(MT_LPM_SMC_USER_SPM_DBG(SPM_DBG_DOE_RC),
			       val ? MT_LPM_SMC_ACT_SET : MT_LPM_SMC_ACT_CLR,
			       id, 0);
		lpm->rc_count++;
	}
}

static bool chopin_pll_off(void __iomem *base, u32 con0, u32 con3, u32 rstb)
{
	u32 val;

	if (!base)
		return false;
	val = readl(base + con0);
	if (!(val & PLL_CON0_EN))
		return false;
	if (rstb) {
		val &= ~rstb;
		writel(val, base + con0);
	}
	val &= ~PLL_CON0_EN;
	writel(val, base + con0);
	val = readl(base + con3) | PLL_CON3_ISO_EN;
	writel(val, base + con3);
	val &= ~PLL_CON3_PWR_ON;
	writel(val, base + con3);
	return true;
}

static void chopin_pll_on(void __iomem *base, u32 con0, u32 con3, u32 rstb)
{
	u32 val;

	if (!base)
		return;
	val = readl(base + con3) | PLL_CON3_PWR_ON;
	writel(val, base + con3);
	udelay(1);
	val &= ~PLL_CON3_ISO_EN;
	writel(val, base + con3);
	udelay(1);
	val = readl(base + con0) | PLL_CON0_EN;
	writel(val, base + con0);
	udelay(20);
	if (rstb) {
		val |= rstb;
		writel(val, base + con0);
	}
}

static int chopin_mdp_mtcmos_off(struct chopin_lpm *lpm)
{
	void __iomem *spm = lpm->spm_base;
	void __iomem *infra = lpm->infra_base;
	u32 prev_en, prev_mm, prev_mm2, prev_sub;
	u32 s1_0, s1_1, s1_2, s2_0, s2_1, s2_2, s2_3, val;

	if (!spm || !infra || !lpm->mdpsys_base)
		return -ENODEV;
	writel((SPM_PROJECT_CODE << 16) | BIT(0), spm + SPM_POWERON_CONFIG_EN);

	/* Snapshot pre-existing bus protection bits owned by DIS/VDEC/VENC so rollback
	 * and resume ONLY release protection bits acquired by this MDP transition,
	 * while still polling full required step ACK masks matching stock clk-mt6885-pg.c.
	 */
	prev_en = readl(infra + INFRA_PROT_EN);
	prev_mm = readl(infra + INFRA_PROT_MM);
	prev_mm2 = readl(infra + INFRA_PROT_MM2);
	prev_sub = readl(infra + INFRA_PROT_SUB);

	s1_0 = MDP_PROT_STEP1_0_MASK & ~prev_en;
	s1_1 = MDP_PROT_STEP1_1_MASK & ~prev_mm;
	s1_2 = MDP_PROT_STEP1_2_MASK & ~prev_mm2;
	s2_0 = MDP_PROT_STEP2_0_MASK & ~(prev_en | s1_0);
	s2_1 = MDP_PROT_STEP2_1_MASK & ~(prev_mm | s1_1);
	s2_2 = MDP_PROT_STEP2_2_MASK & ~(prev_mm2 | s1_2);
	s2_3 = MDP_PROT_STEP2_3_MASK & ~prev_sub;

	if (s1_0)
		writel(s1_0, infra + INFRA_PROT_SET);
	if (readl_poll_timeout_atomic(infra + INFRA_PROT_STA1, val,
				      (val & MDP_PROT_STEP1_0_MASK) == MDP_PROT_STEP1_0_MASK,
				      5, 20000))
		goto err_s1_0;

	if (s1_1)
		writel(s1_1, infra + INFRA_PROT_MM_SET);
	if (readl_poll_timeout_atomic(infra + INFRA_PROT_MM_STA1, val,
				      (val & MDP_PROT_STEP1_1_MASK) == MDP_PROT_STEP1_1_MASK,
				      5, 20000))
		goto err_s1_1;

	if (s1_2)
		writel(s1_2, infra + INFRA_PROT_MM2_SET);
	if (readl_poll_timeout_atomic(infra + INFRA_PROT_MM2_STA1, val,
				      (val & MDP_PROT_STEP1_2_MASK) == MDP_PROT_STEP1_2_MASK,
				      5, 20000))
		goto err_s1_2;

	if (s2_0)
		writel(s2_0, infra + INFRA_PROT_SET);
	if (readl_poll_timeout_atomic(infra + INFRA_PROT_STA1, val,
				      (val & MDP_PROT_STEP2_0_MASK) == MDP_PROT_STEP2_0_MASK,
				      5, 20000))
		goto err_s2_0;

	if (s2_1)
		writel(s2_1, infra + INFRA_PROT_MM_SET);
	if (readl_poll_timeout_atomic(infra + INFRA_PROT_MM_STA1, val,
				      (val & MDP_PROT_STEP2_1_MASK) == MDP_PROT_STEP2_1_MASK,
				      5, 20000))
		goto err_s2_1;

	if (s2_2)
		writel(s2_2, infra + INFRA_PROT_MM2_SET);
	if (readl_poll_timeout_atomic(infra + INFRA_PROT_MM2_STA1, val,
				      (val & MDP_PROT_STEP2_2_MASK) == MDP_PROT_STEP2_2_MASK,
				      5, 20000))
		goto err_s2_2;

	if (s2_3)
		writel(s2_3, infra + INFRA_PROT_SUB_SET);
	if (readl_poll_timeout_atomic(infra + INFRA_PROT_SUB_STA1, val,
				      (val & MDP_PROT_STEP2_3_MASK) == MDP_PROT_STEP2_3_MASK,
				      5, 20000))
		goto err_s2_3;

	/* Record acquired masks before SRAM/MTCMOS shutdown so resume always retains
	 * a tracked recovery path even if SRAM or power-off ACK times out.
	 */
	lpm->mdp_prot_s1_0 = s1_0;
	lpm->mdp_prot_s1_1 = s1_1;
	lpm->mdp_prot_s1_2 = s1_2;
	lpm->mdp_prot_s2_0 = s2_0;
	lpm->mdp_prot_s2_1 = s2_1;
	lpm->mdp_prot_s2_2 = s2_2;
	lpm->mdp_prot_s2_3 = s2_3;

	writel(readl(spm + SPM_MDP_PWR_CON) | MDP_SRAM_PDN, spm + SPM_MDP_PWR_CON);
	if (readl_poll_timeout_atomic(spm + SPM_MDP_PWR_CON, val,
				      (val & MDP_SRAM_PDN_ACK) == MDP_SRAM_PDN_ACK,
				      5, 20000)) {
		writel(readl(spm + SPM_MDP_PWR_CON) & ~MDP_SRAM_PDN, spm + SPM_MDP_PWR_CON);
		if (readl_poll_timeout_atomic(spm + SPM_MDP_PWR_CON, val,
					      !(val & MDP_SRAM_PDN_ACK), 5, 20000)) {
			lpm->mdp_suspended = true;
			pr_err("chopin-lpm: MDP SRAM recovery timeout, keeping bus isolated for resume\n");
			return -ETIMEDOUT;
		}
		goto err_s2_3;
	}

	writel(readl(spm + SPM_MDP_PWR_CON) | SPM_PWR_ISO, spm + SPM_MDP_PWR_CON);
	writel(readl(spm + SPM_MDP_PWR_CON) | SPM_PWR_CLK_DIS, spm + SPM_MDP_PWR_CON);
	writel(readl(spm + SPM_MDP_PWR_CON) & ~SPM_PWR_RST_B, spm + SPM_MDP_PWR_CON);
	writel(readl(spm + SPM_MDP_PWR_CON) & ~SPM_PWR_ON, spm + SPM_MDP_PWR_CON);
	writel(readl(spm + SPM_MDP_PWR_CON) & ~SPM_PWR_ON_2ND, spm + SPM_MDP_PWR_CON);
	if (readl_poll_timeout_atomic(spm + SPM_PWR_STATUS, val,
				      !(val & MDP_PWR_STA_MASK) &&
				      !(readl(spm + SPM_PWR_STATUS_2ND) & MDP_PWR_STA_MASK),
				      5, 20000)) {
		lpm->mdp_suspended = true;
		pr_err("chopin-lpm: MDP MTCMOS power-off ACK timeout, keeping bus isolated for resume\n");
		return -ETIMEDOUT;
	}

	lpm->mdp_suspended = true;
	return 0;

err_s2_3:
	if (s2_3)
		writel(s2_3, infra + INFRA_PROT_SUB_CLR);
err_s2_2:
	if (s2_2)
		writel(s2_2, infra + INFRA_PROT_MM2_CLR);
err_s2_1:
	if (s2_1)
		writel(s2_1, infra + INFRA_PROT_MM_CLR);
err_s2_0:
	if (s2_0)
		writel(s2_0, infra + INFRA_PROT_CLR);
err_s1_2:
	if (s1_2)
		writel(s1_2, infra + INFRA_PROT_MM2_CLR);
err_s1_1:
	if (s1_1)
		writel(s1_1, infra + INFRA_PROT_MM_CLR);
err_s1_0:
	if (s1_0)
		writel(s1_0, infra + INFRA_PROT_CLR);
	lpm->mdp_prot_s1_0 = lpm->mdp_prot_s1_1 = lpm->mdp_prot_s1_2 = 0;
	lpm->mdp_prot_s2_0 = lpm->mdp_prot_s2_1 = lpm->mdp_prot_s2_2 = lpm->mdp_prot_s2_3 = 0;
	pr_warn("chopin-lpm: MDP MTCMOS off timeout, rolled back\n");
	return -ETIMEDOUT;
}

static int chopin_mdp_mtcmos_on(struct chopin_lpm *lpm)
{
	void __iomem *spm = lpm->spm_base;
	void __iomem *infra = lpm->infra_base;
	u32 val;

	if (!spm || !infra || !lpm->mdpsys_base)
		return -ENODEV;
	writel((SPM_PROJECT_CODE << 16) | BIT(0), spm + SPM_POWERON_CONFIG_EN);
	writel(readl(spm + SPM_MDP_PWR_CON) | SPM_PWR_ON, spm + SPM_MDP_PWR_CON);
	writel(readl(spm + SPM_MDP_PWR_CON) | SPM_PWR_ON_2ND, spm + SPM_MDP_PWR_CON);
	if (readl_poll_timeout_atomic(spm + SPM_PWR_STATUS, val,
				      (val & MDP_PWR_STA_MASK) &&
				      (readl(spm + SPM_PWR_STATUS_2ND) & MDP_PWR_STA_MASK),
				      5, 20000)) {
		pr_err("chopin-lpm: MDP MTCMOS power-on ACK timeout, keeping bus isolated\n");
		return -ETIMEDOUT;
	}
	writel(readl(spm + SPM_MDP_PWR_CON) & ~SPM_PWR_CLK_DIS, spm + SPM_MDP_PWR_CON);
	writel(readl(spm + SPM_MDP_PWR_CON) & ~SPM_PWR_ISO, spm + SPM_MDP_PWR_CON);
	writel(readl(spm + SPM_MDP_PWR_CON) | SPM_PWR_RST_B, spm + SPM_MDP_PWR_CON);
	writel(readl(spm + SPM_MDP_PWR_CON) & ~MDP_SRAM_PDN, spm + SPM_MDP_PWR_CON);
	if (readl_poll_timeout_atomic(spm + SPM_MDP_PWR_CON, val,
				      !(val & MDP_SRAM_PDN_ACK), 5, 20000)) {
		pr_err("chopin-lpm: MDP SRAM power-on ACK timeout, keeping bus isolated\n");
		return -ETIMEDOUT;
	}

	if (lpm->mdp_prot_s2_0)
		writel(lpm->mdp_prot_s2_0, infra + INFRA_PROT_CLR);
	if (lpm->mdp_prot_s2_1)
		writel(lpm->mdp_prot_s2_1, infra + INFRA_PROT_MM_CLR);
	if (lpm->mdp_prot_s2_2)
		writel(lpm->mdp_prot_s2_2, infra + INFRA_PROT_MM2_CLR);
	if (lpm->mdp_prot_s2_3)
		writel(lpm->mdp_prot_s2_3, infra + INFRA_PROT_SUB_CLR);
	if (lpm->mdp_prot_s1_0)
		writel(lpm->mdp_prot_s1_0, infra + INFRA_PROT_CLR);
	if (lpm->mdp_prot_s1_1)
		writel(lpm->mdp_prot_s1_1, infra + INFRA_PROT_MM_CLR);
	if (lpm->mdp_prot_s1_2)
		writel(lpm->mdp_prot_s1_2, infra + INFRA_PROT_MM2_CLR);

	/* Stock 4.14 clk-mt6885-pg.c:5111 post-enable hook: restore MDP SMI/GALS CGs */
	writel(MDP_CG_CLR1_INIT, lpm->mdpsys_base + MDP_CG_CLR1);
	lpm->mdp_prot_s1_0 = lpm->mdp_prot_s1_1 = lpm->mdp_prot_s1_2 = 0;
	lpm->mdp_prot_s2_0 = lpm->mdp_prot_s2_1 = lpm->mdp_prot_s2_2 = lpm->mdp_prot_s2_3 = 0;
	lpm->mdp_suspended = false;
	return 0;
}

static int chopin_lpm_suspend_noirq(struct device *dev)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	u32 pwr;

	if (!lpm || !lpm->spm_base)
		return 0;

	lpm->prev_pcm_timer = readl(lpm->spm_base + SPM_BK_PCM_TIMER);
	lpm->gce2_gated = false;
	lpm->plls_suspended = 0;

	/* The GCE-M mailbox owns GCE2 whenever it is enabled in the DT. */
	if (!lpm->gce2_managed && lpm->infra_base &&
	    !(readl(lpm->infra_base + INFRA_CG0_STA) & INFRA_CG0_GCE2_BIT)) {
		writel(INFRA_CG0_GCE2_BIT, lpm->infra_base + INFRA_CG0_SET);
		lpm->gce2_gated = true;
	}

	/* Power off LK-leftover MDP MTCMOS when all other MM domains are already off */
	pwr = readl(lpm->spm_base + SPM_PWR_STATUS) | readl(lpm->spm_base + SPM_PWR_STATUS_2ND);
	if (!lpm->mdp_suspended && lpm->mdpsys_base && !(pwr & MM_NON_MDP_MTCMOS_MASK) &&
	    (readl(lpm->spm_base + SPM_PWR_STATUS) & MDP_PWR_STA_MASK) &&
	    (readl(lpm->spm_base + SPM_PWR_STATUS_2ND) & MDP_PWR_STA_MASK))
		chopin_mdp_mtcmos_off(lpm);

	/* Disable unused LK-leftover PLLs so BL31 SPM can turn off 26MHz crystal */
	if (lpm->apmixed_base) {
		if (chopin_pll_off(lpm->apmixed_base, APMIXED_MSDCPLL_CON0,
				   APMIXED_MSDCPLL_CON3, 0))
			lpm->plls_suspended |= BIT(0);
		pwr = readl(lpm->spm_base + SPM_PWR_STATUS) |
		      readl(lpm->spm_base + SPM_PWR_STATUS_2ND);
		if (!(pwr & MM_ACTIVE_MTCMOS_MASK)) {
			if (chopin_pll_off(lpm->apmixed_base, APMIXED_TVDPLL_CON0,
					   APMIXED_TVDPLL_CON3, 0))
				lpm->plls_suspended |= BIT(1);
			if (chopin_pll_off(lpm->apmixed_base, APMIXED_MMPLL_CON0,
					   APMIXED_MMPLL_CON3, PLL_CON0_RSTB))
				lpm->plls_suspended |= BIT(2);
		}
	}
	return 0;
}

static int chopin_lpm_resume_noirq(struct device *dev)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	u32 dur, v26m, plls = 0;

	if (!lpm || !lpm->spm_base)
		return 0;

	if (lpm->apmixed_base) {
		if (readl(lpm->apmixed_base + APMIXED_UNIVPLL_CON0) & PLL_CON0_EN)
			plls |= BIT(0);
		if (readl(lpm->apmixed_base + APMIXED_MSDCPLL_CON0) & PLL_CON0_EN)
			plls |= BIT(2);
		if (readl(lpm->apmixed_base + APMIXED_TVDPLL_CON0) & PLL_CON0_EN)
			plls |= BIT(3);
		if (readl(lpm->apmixed_base + APMIXED_MMPLL_CON0) & PLL_CON0_EN)
			plls |= BIT(4);
		/* Restore MMPLL/TVDPLL/MSDCPLL before powering MDP back on */
		if (lpm->plls_suspended & BIT(2))
			chopin_pll_on(lpm->apmixed_base, APMIXED_MMPLL_CON0,
				      APMIXED_MMPLL_CON3, PLL_CON0_RSTB);
		if (lpm->plls_suspended & BIT(1))
			chopin_pll_on(lpm->apmixed_base, APMIXED_TVDPLL_CON0,
				      APMIXED_TVDPLL_CON3, 0);
		if (lpm->plls_suspended & BIT(0))
			chopin_pll_on(lpm->apmixed_base, APMIXED_MSDCPLL_CON0,
				      APMIXED_MSDCPLL_CON3, 0);
		lpm->plls_suspended = 0;
	}
	if (lpm->mdp_suspended)
		chopin_mdp_mtcmos_on(lpm);
	if (lpm->gce2_gated && lpm->infra_base) {
		writel(INFRA_CG0_GCE2_BIT, lpm->infra_base + INFRA_CG0_CLR);
		lpm->gce2_gated = false;
	}

	lpm->suspend_count++;
	lpm->last_r12 = readl(lpm->spm_base + SPM_BK_WAKE_EVENT);
	lpm->last_raw_sta = readl(lpm->spm_base + SPM_WAKEUP_STA);
	lpm->last_dbg0 = readl(lpm->spm_base + PCM_WDT_LATCH_SPARE_0);
	lpm->last_dbg1 = readl(lpm->spm_base + PCM_WDT_LATCH_SPARE_1);
	dur = readl(lpm->spm_base + SPM_BK_PCM_TIMER);
	v26m = readl(lpm->spm_base + SPM_BK_VTCXO_DUR);
	lpm->last_dur = dur;
	lpm->last_26m = v26m;
	lpm->last_req0 = readl(lpm->spm_base + SRC_REQ_STA_0);
	lpm->last_req1 = readl(lpm->spm_base + SRC_REQ_STA_1);
	lpm->last_req4 = readl(lpm->spm_base + SRC_REQ_STA_4);
	lpm->last_src_req = readl(lpm->spm_base + SPM_SRC_REQ);
	lpm->last_idle_sta = readl(lpm->spm_base + SUBSYS_IDLE_STA);
	lpm->last_cg_sta = readl(lpm->spm_base + SPM_CG_CHECK_STA);
	lpm->last_blk_cond = (u32)chopin_lpm_smc(
		MT_LPM_SMC_USER_SPM_DBG(SPM_DBG_COND_BLOCK),
		MT_LPM_SMC_ACT_GET, 0, 0);
	{
		int i;

		for (i = 0; i < 8; i++)
			lpm->last_blk_cg[i] = (u32)chopin_lpm_smc(
				MT_LPM_SMC_USER_SPM_DBG(SPM_DBG_BLOCK_DETAIL),
				MT_LPM_SMC_ACT_GET, 0, i);
	}

	if (dur != lpm->prev_pcm_timer) {
		lpm->spm_sleep_count++;
		lpm->total_sleep_32k += dur;
		lpm->total_26m_off_32k += v26m;
	}

	pr_info("chopin-lpm: [SPM] wake r12=0x%08x raw=0x%08x dbg=0x%x/%x dur=%u 26m=%u req0=0x%x req1=0x%x req4=0x%x src=0x%x blk=0x%x plls=0x%x cg=%x/%x/%x/%x/%x/%x/%x/%x\n",
		lpm->last_r12, lpm->last_raw_sta, lpm->last_dbg0, lpm->last_dbg1,
		dur, v26m, lpm->last_req0, lpm->last_req1, lpm->last_req4,
		lpm->last_src_req, lpm->last_blk_cond, plls,
		lpm->last_blk_cg[0], lpm->last_blk_cg[1], lpm->last_blk_cg[2],
		lpm->last_blk_cg[3], lpm->last_blk_cg[4], lpm->last_blk_cg[5],
		lpm->last_blk_cg[6], lpm->last_blk_cg[7]);
	return 0;
}

static ssize_t spm_stats_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);

	return sysfs_emit(buf,
			  "irq_remain=%u res_ctrl=%u rc=%u suspends=%llu spm_sleeps=%llu sleep_32k=%llu off26m_32k=%llu r12=0x%08x raw=0x%08x dbg=0x%x/%x dur=%u off26m=%u req0=0x%x req1=0x%x req4=0x%x src=0x%x blk=0x%x cg=%x/%x/%x/%x/%x/%x/%x/%x\n",
			  lpm->irq_remain_count, lpm->res_ctrl_count, lpm->rc_count,
			  lpm->suspend_count, lpm->spm_sleep_count,
			  lpm->total_sleep_32k, lpm->total_26m_off_32k,
			  lpm->last_r12, lpm->last_raw_sta,
			  lpm->last_dbg0, lpm->last_dbg1,
			  lpm->last_dur, lpm->last_26m,
			  lpm->last_req0, lpm->last_req1, lpm->last_req4,
			  lpm->last_src_req, lpm->last_blk_cond,
			  lpm->last_blk_cg[0], lpm->last_blk_cg[1], lpm->last_blk_cg[2],
			  lpm->last_blk_cg[3], lpm->last_blk_cg[4], lpm->last_blk_cg[5],
			  lpm->last_blk_cg[6], lpm->last_blk_cg[7]);
}
static DEVICE_ATTR_RO(spm_stats);

static struct attribute *chopin_lpm_attrs[] = {
	&dev_attr_spm_stats.attr,
	NULL,
};
ATTRIBUTE_GROUPS(chopin_lpm);

static const struct dev_pm_ops chopin_lpm_pm_ops = {
	NOIRQ_SYSTEM_SLEEP_PM_OPS(chopin_lpm_suspend_noirq, chopin_lpm_resume_noirq)
};

/* Stock 4.14 NCP15WF104F03RC (100K) resistance-to-temperature table (5C steps) */
static const struct {
	int temp_mc;
	int res_ohm;
} chopin_ntc_lut[] = {
	{ -40000, 4397119 }, { -35000, 3088599 }, { -30000, 2197225 },
	{ -25000, 1581881 }, { -20000, 1151037 }, { -15000,  846579 },
	{ -10000,  628988 }, {  -5000,  471632 }, {      0,  357012 },
	{   5000,  272500 }, {  10000,  209710 }, {  15000,  162651 },
	{  20000,  127080 }, {  25000,  100000 }, {  30000,   79222 },
	{  35000,   63167 }, {  40000,   50677 }, {  45000,   40904 },
	{  50000,   33195 }, {  55000,   27091 }, {  60000,   22224 },
	{  65000,   18322 }, {  70000,   15184 }, {  75000,   12635 },
	{  80000,   10566 }, {  85000,    8873 }, {  90000,    7481 },
	{  95000,    6337 }, { 100000,    5384 }, { 105000,    4594 },
	{ 110000,    3934 }, { 115000,    3380 }, { 120000,    2916 },
	{ 125000,    2522 },
};

static int chopin_ntc_res_to_mc(int res)
{
	int i;

	if (res >= chopin_ntc_lut[0].res_ohm)
		return chopin_ntc_lut[0].temp_mc;
	for (i = 1; i < ARRAY_SIZE(chopin_ntc_lut); i++) {
		if (res >= chopin_ntc_lut[i].res_ohm) {
			int r0 = chopin_ntc_lut[i - 1].res_ohm;
			int r1 = chopin_ntc_lut[i].res_ohm;
			int t0 = chopin_ntc_lut[i - 1].temp_mc;
			int t1 = chopin_ntc_lut[i].temp_mc;

			return t0 + (int)div_s64((s64)(r0 - res) * (t1 - t0), r0 - r1);
		}
	}
	return chopin_ntc_lut[ARRAY_SIZE(chopin_ntc_lut) - 1].temp_mc;
}

static int chopin_auxadc_read_ch(struct chopin_lpm *lpm, u8 ch)
{
	u32 val, reg;
	int ret;

	if (!lpm->auxadc_base || !lpm->infra_base || ch >= 16)
		return -ENODEV;

	guard(mutex)(&lpm->auxadc_lock);
	/* Ungate AUXADC clock only for the ~50us conversion so SPM 26M is never blocked */
	writel(INFRA_CG1_AUXADC_BIT, lpm->infra_base + INFRA_CG1_CLR);
	reg = readl(lpm->auxadc_base + AUXADC_MISC);
	if (!(reg & AUXADC_PDN_EN)) {
		writel(reg | AUXADC_PDN_EN, lpm->auxadc_base + AUXADC_MISC);
		usleep_range(200, 300);
	}
	reg = readl(lpm->auxadc_base + AUXADC_CON1);
	writel(reg & ~BIT(ch), lpm->auxadc_base + AUXADC_CON1);
	/* Match mt6577_auxadc: ensure previous DAT.RDY clears before starting new conversion */
	ret = readl_poll_timeout_atomic(lpm->auxadc_base + AUXADC_DAT0 + ch * 4,
					val, !(val & AUXADC_RDY), 10, 5000);
	if (!ret) {
		writel(reg | BIT(ch), lpm->auxadc_base + AUXADC_CON1);
		udelay(30);
		ret = readl_poll_timeout_atomic(lpm->auxadc_base + AUXADC_DAT0 + ch * 4,
						val, (val & AUXADC_RDY), 10, 5000);
	}
	if (!ret)
		ret = val & AUXADC_DAT_MASK;
	writel(INFRA_CG1_AUXADC_BIT, lpm->infra_base + INFRA_CG1_SET);
	return ret;
}

static void chopin_ntc_unregister(void *data)
{
	struct chopin_lpm *lpm = data;
	int i;

	for (i = 0; i < ARRAY_SIZE(lpm->ntc); i++) {
		if (lpm->ntc[i].tzd) {
			thermal_zone_device_unregister(lpm->ntc[i].tzd);
			lpm->ntc[i].tzd = NULL;
		}
	}
}

static int chopin_ntc_get_temp(struct thermal_zone_device *tzd, int *temp)
{
	struct chopin_ntc_zone *z = thermal_zone_device_priv(tzd);
	int raw;
	s64 mv, res;

	raw = chopin_auxadc_read_ch(z->lpm, z->channel);
	if (raw < 0)
		return raw;
	mv = ((s64)raw * AUXADC_VREF_MV) >> 12;
	if (mv <= 10 || mv >= NTC_PULL_UP_MV - 10)
		return -ERANGE;
	res = div64_s64(NTC_PULL_UP_R * mv, NTC_PULL_UP_MV - mv);
	*temp = chopin_ntc_res_to_mc((int)res);
	return 0;
}

static const struct thermal_zone_device_ops chopin_ntc_ops = {
	.get_temp = chopin_ntc_get_temp,
};

static void chopin_ntc_init(struct device *dev, struct chopin_lpm *lpm)
{
	static const struct {
		const char *name;
		u8 channel;
	} map[6] = {
		{ "mtktsAP", 0 },       /* SKIN (ThermalHAL) */
		{ "mtktsbtsmdpa", 1 },  /* POWER_AMPLIFIER (ThermalHAL) */
		{ "mtktsbtsnrpa", 2 },  /* 5G NR PA */
		{ "quiet_therm", 3 },   /* Board quiet thermistor */
		{ "charger_therm", 4 }, /* Charger thermistor */
		{ "lcd_therm", 5 },     /* LCD thermistor */
	};
	int i, ok = 0;

	if (!lpm->auxadc_base || !lpm->infra_base)
		return;

	for (i = 0; i < ARRAY_SIZE(map); i++) {
		struct chopin_ntc_zone *z = &lpm->ntc[i];

		z->lpm = lpm;
		z->name = map[i].name;
		z->channel = map[i].channel;
		z->tzd = thermal_zone_device_register_with_trips(
			z->name, NULL, 0, z, &chopin_ntc_ops, NULL, 0, 0);
		if (!IS_ERR(z->tzd)) {
			thermal_zone_device_enable(z->tzd);
			ok++;
		} else {
			z->tzd = NULL;
		}
	}
	if (ok && devm_add_action_or_reset(dev, chopin_ntc_unregister, lpm)) {
		dev_warn(dev, "failed to register NTC cleanup action\n");
		return;
	}
	dev_info(dev, "registered %d/6 AUXADC NTC thermal zones (mtktsAP/mdpa/nrpa/quiet/charger/lcd)\n", ok);
}

/* ========================================================================
 * Stock 4.14 Xiaomi /sys/class/thermal/thermal_message interface
 * Used by mi_thermald & Android PowerKeeper/Framework for scene & screen state.
 * ======================================================================== */
static ssize_t sconfig_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%d\n", READ_ONCE(lpm->tm_sconfig));
}
static ssize_t sconfig_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	WRITE_ONCE(lpm->tm_sconfig, val);
	sysfs_notify(&dev->kobj, NULL, "sconfig");
	return count;
}
static DEVICE_ATTR(sconfig, 0664, sconfig_show, sconfig_store);

static ssize_t balance_mode_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%d\n", READ_ONCE(lpm->tm_balance_mode));
}
static ssize_t balance_mode_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	WRITE_ONCE(lpm->tm_balance_mode, val);
	return count;
}
static DEVICE_ATTR(balance_mode, 0664, balance_mode_show, balance_mode_store);

static ssize_t boost_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);

	guard(mutex)(&lpm->tm_lock);
	return sysfs_emit(buf, "%s\n", lpm->tm_boost);
}
static ssize_t boost_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	size_t n = min(count, sizeof(lpm->tm_boost) - 1);

	guard(mutex)(&lpm->tm_lock);
	memcpy(lpm->tm_boost, buf, n);
	lpm->tm_boost[n] = '\0';
	strim(lpm->tm_boost);
	return count;
}
static DEVICE_ATTR(boost, 0664, boost_show, boost_store);

static int chopin_charge_scene;
int chopin_thermal_scene(void);
int chopin_thermal_scene(void)
{
	return READ_ONCE(chopin_charge_scene);
}
EXPORT_SYMBOL_GPL(chopin_thermal_scene);

static ssize_t charge_control_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%d\n", READ_ONCE(lpm->tm_charge_control));
}
static ssize_t charge_control_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	WRITE_ONCE(lpm->tm_charge_control, val);
	WRITE_ONCE(chopin_charge_scene, val);
	return count;
}
static DEVICE_ATTR(charge_control, 0664, charge_control_show, charge_control_store);

static ssize_t temp_state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%d\n", READ_ONCE(lpm->tm_temp_state));
}
static ssize_t temp_state_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	WRITE_ONCE(lpm->tm_temp_state, val);
	return count;
}
static DEVICE_ATTR(temp_state, 0664, temp_state_show, temp_state_store);

static ssize_t voice_receiver_state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%d\n", READ_ONCE(lpm->tm_voice_receiver));
}
static ssize_t voice_receiver_state_store(struct device *dev, struct device_attribute *attr,
					  const char *buf, size_t count)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	WRITE_ONCE(lpm->tm_voice_receiver, val);
	return count;
}
static DEVICE_ATTR(voice_receiver_state, 0664, voice_receiver_state_show, voice_receiver_state_store);

extern int chopin_cpu_set_cluster_max(int cluster, int max_khz);

static ssize_t cpu_limits_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);

	guard(mutex)(&lpm->tm_lock);
	return sysfs_emit(buf, "%s\n", lpm->tm_cpu_limits);
}
static ssize_t cpu_limits_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	char kbuf[64];
	size_t n = min(count, sizeof(kbuf) - 1);
	unsigned int cpu = 0;
	int max_khz = -1, cluster, ret = 0;
	int (*set_max)(int, int);

	memcpy(kbuf, buf, n);
	kbuf[n] = '\0';
	strim(kbuf);
	if (sscanf(kbuf, "cpu%u %d", &cpu, &max_khz) != 2 || cpu > 7 || max_khz < -1)
		return -EINVAL;
	cluster = (cpu < 4) ? 0 : (cpu < 7 ? 1 : 2);
	set_max = symbol_get(chopin_cpu_set_cluster_max);
	if (!set_max)
		return -ENODEV;
	ret = set_max(cluster, max_khz);
	symbol_put(chopin_cpu_set_cluster_max);
	if (ret)
		return ret;
	guard(mutex)(&lpm->tm_lock);
	strscpy(lpm->tm_cpu_limits, kbuf, sizeof(lpm->tm_cpu_limits));
	return count;
}
static DEVICE_ATTR(cpu_limits, 0664, cpu_limits_show, cpu_limits_store);

static ssize_t screen_state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%d\n", READ_ONCE(lpm->tm_screen_state));
}
static ssize_t screen_state_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	WRITE_ONCE(lpm->tm_screen_state, val ? 1 : 0);
	sysfs_notify(&dev->kobj, NULL, "screen_state");
	return count;
}
static DEVICE_ATTR(screen_state, 0664, screen_state_show, screen_state_store);

static ssize_t board_sensor_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "VIRTUAL-SENSOR\n");
}
static DEVICE_ATTR(board_sensor, 0444, board_sensor_show, NULL);

static ssize_t board_sensor_temp_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	int temp = 0;
	bool overridden;

	scoped_guard(mutex, &lpm->tm_lock) {
		overridden = lpm->tm_board_temp_set;
		temp = lpm->tm_board_temp_override;
	}
	if (overridden)
		return sysfs_emit(buf, "%d\n", temp);
	if (lpm->ntc[3].tzd && !chopin_ntc_get_temp(lpm->ntc[3].tzd, &temp))
		return sysfs_emit(buf, "%d\n", temp);
	return -ENODATA;
}
static ssize_t board_sensor_temp_store(struct device *dev, struct device_attribute *attr,
				       const char *buf, size_t count)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	guard(mutex)(&lpm->tm_lock);
	lpm->tm_board_temp_override = val;
	lpm->tm_board_temp_set = (val != 0);
	return count;
}
static DEVICE_ATTR(board_sensor_temp, 0664, board_sensor_temp_show, board_sensor_temp_store);

static ssize_t charger_temp_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	int temp = 0;
	bool overridden;

	scoped_guard(mutex, &lpm->tm_lock) {
		overridden = lpm->tm_charger_temp_set;
		temp = lpm->tm_charger_temp_override;
	}
	if (overridden)
		return sysfs_emit(buf, "%d\n", temp);
	if (lpm->ntc[4].tzd && !chopin_ntc_get_temp(lpm->ntc[4].tzd, &temp))
		return sysfs_emit(buf, "%d\n", temp);
	return -ENODATA;
}
static ssize_t charger_temp_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct chopin_lpm *lpm = dev_get_drvdata(dev);
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	guard(mutex)(&lpm->tm_lock);
	lpm->tm_charger_temp_override = val;
	lpm->tm_charger_temp_set = (val != 0);
	return count;
}
static DEVICE_ATTR(charger_temp, 0664, charger_temp_show, charger_temp_store);

static ssize_t usb_online_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct power_supply *psy = power_supply_get_by_name("usb");
	union power_supply_propval val = {};
	int online = 0;

	if (psy) {
		if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_ONLINE, &val))
			online = val.intval ? 1 : 0;
		power_supply_put(psy);
	}
	return sysfs_emit(buf, "%d\n", online);
}
static DEVICE_ATTR(usb_online, 0444, usb_online_show, NULL);

static struct attribute *chopin_tm_attrs[] = {
	&dev_attr_sconfig.attr,
	&dev_attr_balance_mode.attr,
	&dev_attr_boost.attr,
	&dev_attr_charge_control.attr,
	&dev_attr_temp_state.attr,
	&dev_attr_voice_receiver_state.attr,
	&dev_attr_cpu_limits.attr,
	&dev_attr_screen_state.attr,
	&dev_attr_board_sensor.attr,
	&dev_attr_board_sensor_temp.attr,
	&dev_attr_charger_temp.attr,
	&dev_attr_usb_online.attr,
	NULL,
};
ATTRIBUTE_GROUPS(chopin_tm);

/* Lifetime of the notification target is independent of the touch and
 * charger modules. Do not call back into either driver under this mutex.
 */
static DEFINE_MUTEX(chopin_tm_notify_lock);
static struct chopin_lpm *chopin_tm_live;

void chopin_thermal_display_notify(bool on);
void chopin_thermal_display_notify(bool on)
{
	struct chopin_lpm *lpm;

	guard(mutex)(&chopin_tm_notify_lock);
	lpm = chopin_tm_live;
	if (!lpm || READ_ONCE(lpm->tm_screen_state) == on)
		return;
	WRITE_ONCE(lpm->tm_screen_state, on);
	sysfs_notify(&lpm->tm_dev->kobj, NULL, "screen_state");
}
EXPORT_SYMBOL_GPL(chopin_thermal_display_notify);

static int chopin_tm_usb_notify(struct notifier_block *nb, unsigned long action, void *data)
{
	struct power_supply *psy = data;

	if (action != PSY_EVENT_PROP_CHANGED || strcmp(psy->desc->name, "usb"))
		return NOTIFY_DONE;
	guard(mutex)(&chopin_tm_notify_lock);
	if (chopin_tm_live)
		sysfs_notify(&chopin_tm_live->tm_dev->kobj, NULL, "usb_online");
	return NOTIFY_OK;
}

static struct notifier_block chopin_tm_psy_nb = {
	.notifier_call = chopin_tm_usb_notify,
};

static void chopin_tm_unregister(void *data)
{
	struct chopin_lpm *lpm = data;

	mutex_lock(&chopin_tm_notify_lock);
	if (chopin_tm_live == lpm)
		chopin_tm_live = NULL;
	mutex_unlock(&chopin_tm_notify_lock);
	if (lpm->tm_psy_registered)
		power_supply_unreg_notifier(&chopin_tm_psy_nb);
	if (lpm->tm_dev) {
		device_unregister(lpm->tm_dev);
		lpm->tm_dev = NULL;
	}
}

static void chopin_thermal_message_init(struct device *dev, struct chopin_lpm *lpm)
{
	struct device *tz_dev;

	if (!lpm->ntc[0].tzd)
		return;
	tz_dev = thermal_zone_device(lpm->ntc[0].tzd);
	if (!tz_dev || !tz_dev->class)
		return;
	mutex_init(&lpm->tm_lock);
	lpm->tm_sconfig = 0;
	lpm->tm_screen_state = 1;
	lpm->tm_dev = device_create_with_groups(tz_dev->class, NULL, 0, lpm,
						chopin_tm_groups, "thermal_message");
	if (IS_ERR(lpm->tm_dev)) {
		dev_warn(dev, "failed to create thermal_message: %ld\n", PTR_ERR(lpm->tm_dev));
		lpm->tm_dev = NULL;
		return;
	}
	if (devm_add_action_or_reset(dev, chopin_tm_unregister, lpm)) {
		dev_warn(dev, "failed to register thermal_message cleanup\n");
		return;
	}
	mutex_lock(&chopin_tm_notify_lock);
	chopin_tm_live = lpm;
	mutex_unlock(&chopin_tm_notify_lock);
	lpm->tm_psy_registered = !power_supply_reg_notifier(&chopin_tm_psy_nb);
	dev_info(dev, "registered /sys/class/thermal/thermal_message\n");
}

static int chopin_lpm_probe(struct platform_device *pdev)
{
	struct chopin_lpm *lpm;

	lpm = devm_kzalloc(&pdev->dev, sizeof(*lpm), GFP_KERNEL);
	if (!lpm)
		return -ENOMEM;

	mutex_init(&lpm->auxadc_lock);
	lpm->spm_base = devm_ioremap(&pdev->dev, SPM_BASE_PA, 0x1000);
	if (!lpm->spm_base)
		dev_warn(&pdev->dev, "failed to map SPM registers\n");
	lpm->infra_base = devm_ioremap(&pdev->dev, INFRACFG_AO_PA, 0x1000);
	lpm->apmixed_base = devm_ioremap(&pdev->dev, APMIXED_BASE_PA, 0x1000);
	lpm->auxadc_base = devm_ioremap(&pdev->dev, AUXADC_BASE_PA, 0x1000);
	lpm->mdpsys_base = devm_ioremap(&pdev->dev, MDPSYS_BASE_PA, 0x1000);

	/* Gate unused LK-leftover INFRA peripheral clocks that block SPM 26M off */
	if (lpm->infra_base) {
		writel(CHOPIN_UNUSED_CG0_MASK, lpm->infra_base + INFRA_CG0_SET);
		writel(CHOPIN_UNUSED_CG1_MASK | INFRA_CG1_AUXADC_BIT,
		       lpm->infra_base + INFRA_CG1_SET);
		writel(CHOPIN_UNUSED_CG2_MASK, lpm->infra_base + INFRA_CG2_SET);
		writel(CHOPIN_UNUSED_CG3_MASK, lpm->infra_base + INFRA_CG3_SET);
	}

	chopin_lpm_parse_irq_remain(pdev->dev.of_node, lpm);
	chopin_lpm_parse_res_rc(pdev->dev.of_node, lpm);
	chopin_ntc_init(&pdev->dev, lpm);
	{
		struct device_node *gce = of_find_node_by_path("/gce_mbox_m@10318000");

		lpm->gce2_managed = gce && of_device_is_available(gce);
		of_node_put(gce);
	}
	chopin_thermal_message_init(&pdev->dev, lpm);

	platform_set_drvdata(pdev, lpm);
	g_lpm = lpm;
	dev_info(&pdev->dev,
		 "MT6893 LPM initialized: irq_remain=%u resource_ctrl=%u constraints=%u\n",
		 lpm->irq_remain_count, lpm->res_ctrl_count, lpm->rc_count);
	return 0;
}

static const struct of_device_id chopin_lpm_of_match[] = {
	{ .compatible = "mediatek,mtk-lpm" },
	{}
};

static struct platform_driver chopin_lpm_driver = {
	.probe = chopin_lpm_probe,
	.driver = {
		.name = "chopin-lpm",
		.of_match_table = chopin_lpm_of_match,
		.pm = pm_sleep_ptr(&chopin_lpm_pm_ops),
		.dev_groups = chopin_lpm_groups,
	},
};

/* Retained WFI fallback when arm,idle-state is absent */
static __cpuidle int chopin_wfi(struct cpuidle_device *dev,
				struct cpuidle_driver *drv, int index)
{
#ifdef MODULE
	struct arm_cpuidle_irq_context context;

	arm_cpuidle_save_irq_context(&context);
	dsb(sy);
	wfi();
	arm_cpuidle_restore_irq_context(&context);
#else
	cpu_do_idle();
#endif
	return index;
}

static struct cpuidle_driver chopin_idle = {
	.name = "chopin-wfi",
	.owner = THIS_MODULE,
	.safe_state_index = 0,
	.state_count = 2,
	.states = {
		{
			.name = "WFI",
			.desc = "ARM WFI, local timer",
			.enter = chopin_wfi,
			.exit_latency = 1,
			.target_residency = 1,
		}, {
			.name = "WFI-TIMER",
			.desc = "ARM WFI, local timer stopped",
			.enter = chopin_wfi,
			.enter_s2idle = chopin_wfi,
			.flags = CPUIDLE_FLAG_TIMER_STOP,
			.exit_latency = 50,
			.target_residency = 1500,
		}
	},
};

static int __init chopin_idle_init(void)
{
	struct device_node *psci_state;
	int ret;

	if (!of_machine_is_compatible("mediatek,MT6893"))
		return 0;

	ret = platform_driver_register(&chopin_lpm_driver);
	if (ret)
		pr_err("chopin-lpm: driver registration failed: %d\n", ret);

	if (!of_property_read_bool(of_root, "xiaomi,chopin-idle-wfi"))
		return 0;
	psci_state = of_find_compatible_node(NULL, NULL, "arm,idle-state");
	if (psci_state) {
		of_node_put(psci_state);
		pr_info("chopin-idle: arm,idle-state active in DT, keeping cpuidle-psci\n");
		return 0;
	}
	ret = cpuidle_register(&chopin_idle, NULL);
	pr_info("chopin WFI timer profile registration=%d\n", ret);
	return ret;
}
late_initcall(chopin_idle_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin MT6893 LPM/SPM s2idle driver and retained WFI fallback");
