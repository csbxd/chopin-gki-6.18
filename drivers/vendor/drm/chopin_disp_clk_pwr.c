// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real MT6893/MT6885 MMSYS clock gate provider (dispsys_config@14116000),
 * SCP_SYS_DIS MTCMOS power-domain clock provider (scpsys@10001000 / SPM 0x10006000),
 * SMI LARB0/LARB1 runtime-PM & WRR helper, CMDQ OF event parser, and
 * leds-mtk-disp backlight notifier bridge for chopin GKI 6.18.
 */
#include <linux/chopin_bus.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/fwnode.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/leds.h>
#include <linux/pm_runtime.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/suspend.h>
#include "dt-bindings/clock/mt6885-clk.h"
#include "leds-mtk-disp.h"
#include "mtk_leds_drv.h"
#include <linux/dma-mapping.h>

/* ---- KMI-pure /chosen/bootargs reader (replaces non-KMI saved_command_line) ---- */
const char *chopin_get_bootargs(void)
{
	static const char *cached;
	struct device_node *np;

	if (cached)
		return cached;
	np = of_find_node_by_path("/chosen");
	if (np) {
		if (of_property_read_string(np, "bootargs", &cached))
			cached = "";
		of_node_put(np);
	} else {
		cached = "";
	}
	return cached;
}

/* ---- Local CMDQ DMA buffer alloc/free (identical to chopin_vcodec cmdq_mbox_buf_alloc) ---- */
void *chopin_cmdq_mbox_buf_alloc(struct device *dev, dma_addr_t *pa_out)
{
	dma_addr_t pa = 0;
	void *va = dma_alloc_coherent(dev, CMDQ_BUF_ALLOC_SIZE, &pa, GFP_KERNEL);

	if (!va)
		return NULL;
	if (pa_out)
		*pa_out = pa;
	return va;
}

void chopin_cmdq_mbox_buf_free(struct device *dev, void *va, dma_addr_t pa)
{
	if (va)
		dma_free_coherent(dev, CMDQ_BUF_ALLOC_SIZE, va, pa);
}

unsigned int chopin_drm_debug;
struct ion_device *g_ion_device;

/* ---- Panel initialized & double-click state ---- */
static bool chopin_panel_init_state = true;

bool is_tp_doubleclick_enable(void)
{
	return chopin_bus_touch_doubleclick_enabled();
}

bool chopin_panel_is_initialized(void *panel)
{
	return panel ? READ_ONCE(chopin_panel_init_state) : false;
}

void chopin_panel_set_initialized(void *panel, bool init)
{
	if (panel)
		WRITE_ONCE(chopin_panel_init_state, init);
}

/* ---- CMDQ OF event parser (matches 4.14 mtk-cmdq-helper.c) ---- */
s32 chopin_cmdq_dev_get_event(struct device *dev, const char *name)
{
	s32 index;
	struct of_phandle_args spec = { 0 };
	s32 result;

	if (!dev || !dev->of_node || !name)
		return -EINVAL;

	index = of_property_match_string(dev->of_node, "gce-event-names", name);
	if (index < 0)
		return index;

	if (of_parse_phandle_with_args(dev->of_node, "gce-events",
				       "#gce-event-cells", index, &spec))
		return -ENODEV;

	result = spec.args[0];
	of_node_put(spec.np);
	return result;
}

/* ========================================================================
 * Part 1: Real MMSYS (dispsys_config@14116000) Clock Gate Provider
 * Matches 4.14 drivers/clk/mediatek/clk-mt6885.c mmsys_config_clks[]
 * ======================================================================== */
#define MMSYS_PA		0x14116000UL
#define CG_CON0_STA		0x100
#define CG_CON0_SET		0x104
#define CG_CON0_CLR		0x108
#define CG_CON1_STA		0x110
#define CG_CON1_SET		0x114
#define CG_CON1_CLR		0x118
#define CG_CON2_STA		0x1a0
#define CG_CON2_SET		0x1a4
#define CG_CON2_CLR		0x1a8

struct chopin_mm_gate_desc {
	u16 id;
	const char *name;
	u16 sta_ofs;
	u16 set_ofs;
	u16 clr_ofs;
	u8 bit;
	bool dummy_disable; /* GATE_DUMMY in 4.14: ungate on enable, keep ungated */
};

#define MM_G0(id, name, bit) \
	{ (id), (name), CG_CON0_STA, CG_CON0_SET, CG_CON0_CLR, (bit), false }
#define MM_G1(id, name, bit) \
	{ (id), (name), CG_CON1_STA, CG_CON1_SET, CG_CON1_CLR, (bit), false }
#define MM_G1_D(id, name, bit) \
	{ (id), (name), CG_CON1_STA, CG_CON1_SET, CG_CON1_CLR, (bit), true }
#define MM_G2(id, name, bit) \
	{ (id), (name), CG_CON2_STA, CG_CON2_SET, CG_CON2_CLR, (bit), false }

static const struct chopin_mm_gate_desc chopin_mm_gates[] = {
	/* MMSYS_CG_CON0 */
	MM_G0(MM_DISP_RSZ0,       "mm_disp_rsz0",       0),
	MM_G0(MM_DISP_RSZ1,       "mm_disp_rsz1",       1),
	MM_G0(MM_DISP_OVL0,       "mm_disp_ovl0",       2),
	MM_G0(MM_INLINEROT,       "mm_inlinerot",       3),
	MM_G0(MM_MDP_TDSHP4,      "mm_mdp_tdshp4",      4),
	MM_G0(MM_MDP_TDSHP5,      "mm_mdp_tdshp5",      5),
	MM_G0(MM_MDP_AAL4,        "mm_mdp_aal4",        6),
	MM_G0(MM_MDP_AAL5,        "mm_mdp_aal5",        7),
	MM_G0(MM_MDP_HDR4,        "mm_mdp_hdr4",        8),
	MM_G0(MM_MDP_HDR5,        "mm_mdp_hdr5",        9),
	MM_G0(MM_MDP_RSZ4,        "mm_mdp_rsz4",       10),
	MM_G0(MM_MDP_RSZ5,        "mm_mdp_rsz5",       11),
	MM_G0(MM_MDP_RDMA4,       "mm_mdp_rdma4",      12),
	MM_G0(MM_MDP_RDMA5,       "mm_mdp_rdma5",      13),
	MM_G0(MM_DISP_FAKE_ENG0,  "mm_disp_fake_eng0", 14),
	MM_G0(MM_DISP_FAKE_ENG1,  "mm_disp_fake_eng1", 15),
	MM_G0(MM_DISP_OVL0_2L,    "mm_disp_ovl0_2l",   16),
	MM_G0(MM_DISP_OVL1_2L,    "mm_disp_ovl1_2l",   17),
	MM_G0(MM_DISP_OVL2_2L,    "mm_disp_ovl2_2l",   18),
	MM_G0(MM_DISP_MUTEX0,     "mm_disp_mutex0",    19),
	MM_G0(MM_DISP_OVL1,       "mm_disp_ovl1",      20),
	MM_G0(MM_DISP_OVL3_2L,    "mm_disp_ovl3_2l",   21),
	MM_G0(MM_DISP_CCORR0,     "mm_disp_ccorr0",    22),
	MM_G0(MM_DISP_CCORR1,     "mm_disp_ccorr1",    23),
	MM_G0(MM_DISP_COLOR0,     "mm_disp_color0",    24),
	MM_G0(MM_DISP_COLOR1,     "mm_disp_color1",    25),
	MM_G0(MM_DISP_POSTMASK0,  "mm_disp_postmask0", 26),
	MM_G0(MM_DISP_POSTMASK1,  "mm_disp_postmask1", 27),
	MM_G0(MM_DISP_DITHER0,    "mm_disp_dither0",   28),
	MM_G0(MM_DISP_DITHER1,    "mm_disp_dither1",   29),
	MM_G0(MM_DISP_DSI0,       "mm_disp_dsi0",      30),
	MM_G0(MM_DISP_DSI1,       "mm_disp_dsi1",      31),
	/* MMSYS_CG_CON1 */
	MM_G1(MM_DISP_GAMMA0,     "mm_disp_gamma0",     0),
	MM_G1(MM_DISP_GAMMA1,     "mm_disp_gamma1",     1),
	MM_G1(MM_DISP_AAL0,       "mm_disp_aal0",       2),
	MM_G1(MM_DISP_AAL1,       "mm_disp_aal1",       3),
	MM_G1(MM_DISP_WDMA0,      "mm_disp_wdma0",      4),
	MM_G1(MM_DISP_WDMA1,      "mm_disp_wdma1",      5),
	MM_G1(MM_DISP_RDMA0,      "mm_disp_rdma0",      8),
	MM_G1(MM_DISP_RDMA1,      "mm_disp_rdma1",      9),
	MM_G1(MM_DISP_RDMA4,      "mm_disp_rdma4",     10),
	MM_G1(MM_DISP_RDMA5,      "mm_disp_rdma5",     11),
	MM_G1(MM_DISP_DSC_WRAP,   "mm_disp_dsc_wrap",  12),
	MM_G1(MM_DISP_DP_INTF,    "mm_disp_dp_intf",   13),
	MM_G1(MM_DISP_MERGE0,     "mm_disp_merge0",    14),
	MM_G1(MM_DISP_MERGE1,     "mm_disp_merge1",    15),
	MM_G1_D(MM_SMI_COMMON,    "mm_smi_common",     19),
	MM_G1_D(MM_SMI_GALS,      "mm_smi_gals",       23),
	MM_G1_D(MM_SMI_INFRA,     "mm_smi_infra",      27),
	MM_G1_D(MM_SMI_IOMMU,     "mm_smi_iommu",      31),
	/* MMSYS_CG_CON2 */
	MM_G2(MM_DSI_DSI0,        "mm_dsi_dsi0",        0),
	MM_G2(MM_DSI_DSI1,        "mm_dsi_dsi1",        8),
	MM_G2(MM_DP_INTF,         "mm_dp_intf",        16),
	MM_G2(MM_26MHZ,           "mm_26mhz",          24),
	MM_G2(MM_32KHZ,           "mm_32khz",          25),
};

struct chopin_mm_clk {
	struct clk_hw hw;
	const struct chopin_mm_gate_desc *desc;
};

static void __iomem *g_mmsys_base;
static void __iomem *g_spm_base;
static void __iomem *g_infra_base;
static struct device_node *g_mmsys_np;
static struct device_node *g_scpsys_np;
static struct clk_hw_onecell_data *g_mm_clk_data;
static struct chopin_mm_clk *g_mm_clks;
static DEFINE_SPINLOCK(g_mm_cg_lock);
static DEFINE_MUTEX(g_dis_pwr_lock);
static bool g_mm_provider_added;
static bool g_scp_provider_added;
static bool g_lk_disp_active;

bool chopin_lk_display_active(void)
{
	return g_lk_disp_active;
}

static bool chopin_dis_hw_is_on(void)
{
	if (!g_spm_base)
		return false;
	return (readl(g_spm_base + 0x16c) & BIT(20)) &&
	       (readl(g_spm_base + 0x170) & BIT(20)) &&
	       ((readl(g_spm_base + 0x350) & 0x111f) == 0xd);
}

static int chopin_mm_cg_enable(struct clk_hw *hw)
{
	struct chopin_mm_clk *mc = container_of(hw, struct chopin_mm_clk, hw);
	unsigned long flags;

	if (!g_mmsys_base || !chopin_dis_hw_is_on())
		return 0;

	spin_lock_irqsave(&g_mm_cg_lock, flags);
	writel(BIT(mc->desc->bit), g_mmsys_base + mc->desc->clr_ofs);
	readl(g_mmsys_base + mc->desc->sta_ofs);
	spin_unlock_irqrestore(&g_mm_cg_lock, flags);
	return 0;
}

static void chopin_mm_cg_disable(struct clk_hw *hw)
{
	struct chopin_mm_clk *mc = container_of(hw, struct chopin_mm_clk, hw);
	unsigned long flags;

	if (mc->desc->dummy_disable || !g_mmsys_base || !chopin_dis_hw_is_on())
		return;

	spin_lock_irqsave(&g_mm_cg_lock, flags);
	writel(BIT(mc->desc->bit), g_mmsys_base + mc->desc->set_ofs);
	readl(g_mmsys_base + mc->desc->sta_ofs);
	spin_unlock_irqrestore(&g_mm_cg_lock, flags);
}

static int chopin_mm_cg_is_enabled(struct clk_hw *hw)
{
	struct chopin_mm_clk *mc = container_of(hw, struct chopin_mm_clk, hw);

	if (!g_mmsys_base || !chopin_dis_hw_is_on())
		return 0;
	return !(readl(g_mmsys_base + mc->desc->sta_ofs) & BIT(mc->desc->bit));
}

static unsigned long chopin_mm_cg_recalc_rate(struct clk_hw *hw, unsigned long parent_rate)
{
	struct chopin_mm_clk *mc = container_of(hw, struct chopin_mm_clk, hw);

	if (mc->desc->id == MM_26MHZ)
		return 26000000UL;
	if (mc->desc->id == MM_32KHZ)
		return 32768UL;
	return 546000000UL; /* MT6893 disp_sel nominal 546 MHz */
}

static const struct clk_ops chopin_mm_cg_ops = {
	.enable = chopin_mm_cg_enable,
	.disable = chopin_mm_cg_disable,
	.is_enabled = chopin_mm_cg_is_enabled,
	.recalc_rate = chopin_mm_cg_recalc_rate,
};

/* ========================================================================
 * Part 2: Real SCP_SYS_DIS (MTCMOS) Power Domain Clock Provider
 * Exact MT6893/MT6885 sequence from 4.14 clk-mt6885-pg.c spm_mtcmos_ctrl_dis()
 * ======================================================================== */
#define SPM_PA			0x10006000UL
#define INFRA_PA		0x10001000UL
#define SPM_PROJECT_CODE	0x0b16U
#define POWERON_CONFIG_EN	0x0000
#define PWR_STATUS		0x016c
#define PWR_STATUS_2ND		0x0170
#define DIS_PWR_CON		0x0350
#define PWR_RST_B		BIT(0)
#define PWR_ISO			BIT(1)
#define PWR_ON			BIT(2)
#define PWR_ON_2ND		BIT(3)
#define PWR_CLK_DIS		BIT(4)
#define DIS_SRAM_PDN		BIT(8)
#define DIS_SRAM_PDN_ACK	BIT(12)
#define DIS_PWR_STA_MASK	BIT(20)

#define INFRA_PROT_EN		0x0220
#define INFRA_PROT_SET		0x02a0
#define INFRA_PROT_CLR		0x02a4
#define INFRA_PROT_STA1		0x0228
#define INFRA_PROT_MM		0x02d0
#define INFRA_PROT_MM_SET	0x02d4
#define INFRA_PROT_MM_CLR	0x02d8
#define INFRA_PROT_MM_STA1	0x02ec
#define INFRA_PROT_SUB		0x0bb4
#define INFRA_PROT_SUB_SET	0x0bb8
#define INFRA_PROT_SUB_CLR	0x0bbc
#define INFRA_PROT_SUB_STA1	0x0bc4

#define DIS_PROT_STEP1_0_MASK	(BIT(0) | BIT(6) | BIT(8) | BIT(10) | BIT(12) | \
				 BIT(14) | BIT(16) | BIT(20) | BIT(24) | BIT(26))
#define DIS_PROT_STEP2_0_MASK	BIT(6)
#define DIS_PROT_STEP2_1_MASK	(BIT(1) | BIT(7) | BIT(9) | BIT(15) | BIT(17) | \
				 BIT(21) | BIT(25) | BIT(27))
#define DIS_PROT_STEP2_2_MASK	BIT(21)

static struct clk_hw g_scp_dis_hw;
static bool g_scp_dis_registered;

/* With g_dis_pwr_lock held, remember precisely the protections that
 * DIS acquired. The cold-start default preserves the LK handoff path.
 */
static u32 dis_s1_mm = DIS_PROT_STEP1_0_MASK;
static u32 dis_s2_en = DIS_PROT_STEP2_0_MASK;
static u32 dis_s2_mm = DIS_PROT_STEP2_1_MASK;
static u32 dis_s2_sub = DIS_PROT_STEP2_2_MASK;

/* Preserve MM_IOMMU0 (1411a000) + LARB0/1 NONSEC_CON across DIS MTCMOS off/on */
static void __iomem *g_m4u0_base;
static void __iomem *g_larb_save_base[2];
static void __iomem *g_smi_save_base;
static bool g_m4u0_saved;
static u32 g_m4u0_pt_base, g_m4u0_misc, g_m4u0_dcm, g_m4u0_wrlen;
static u32 g_m4u0_ctrl, g_m4u0_ivrp, g_m4u0_vld_pa, g_m4u0_int0, g_m4u0_int_main;
static u32 g_larb_nonsec[2][17];
static bool g_larb_saved[2];

static void chopin_dis_save_mmu_smi(void)
{
	int l, i;

	if (!g_m4u0_base)
		g_m4u0_base = ioremap(0x1411a000UL, 0x200);
	if (g_m4u0_base) {
		u32 pt = readl(g_m4u0_base + 0x000);
		if (pt) {
			g_m4u0_pt_base = pt;
			g_m4u0_misc = readl(g_m4u0_base + 0x048);
			g_m4u0_dcm = readl(g_m4u0_base + 0x050);
			g_m4u0_wrlen = readl(g_m4u0_base + 0x054);
			g_m4u0_ctrl = readl(g_m4u0_base + 0x110);
			g_m4u0_ivrp = readl(g_m4u0_base + 0x114);
			g_m4u0_vld_pa = readl(g_m4u0_base + 0x118);
			g_m4u0_int0 = readl(g_m4u0_base + 0x120);
			g_m4u0_int_main = readl(g_m4u0_base + 0x124);
			g_m4u0_saved = true;
		}
	}
	for (l = 0; l < 2; l++) {
		if (!g_larb_save_base[l])
			g_larb_save_base[l] = ioremap(l == 0 ? 0x14118000UL : 0x14119000UL, 0x500);
		if (g_larb_save_base[l]) {
			for (i = 0; i < 17; i++)
				g_larb_nonsec[l][i] = readl(g_larb_save_base[l] + 0x380 + 4 * i);
			g_larb_saved[l] = true;
		}
	}
}

static void chopin_dis_restore_mmu_smi(void)
{
	int l, i;

	if (!g_smi_save_base)
		g_smi_save_base = ioremap(0x1411f000UL, 0x500);
	if (g_smi_save_base) {
		writel(0xb, g_smi_save_base + 0x100);
		writel(0x4514, g_smi_save_base + 0x220);
		writel(0x0e100e10, g_smi_save_base + 0x234);
		writel(0x0506090a, g_smi_save_base + 0x238);
		writel(0x0506090a, g_smi_save_base + 0x23c);
	}
	for (l = 0; l < 2; l++) {
		if (g_larb_saved[l] && g_larb_save_base[l]) {
			for (i = 5; i <= 7; i++)
				writel(7, g_larb_save_base[l] + 0x100 + 4 * i);
			for (i = 0; i < 17; i++)
				writel(g_larb_nonsec[l][i], g_larb_save_base[l] + 0x380 + 4 * i);
		}
	}
	if (g_m4u0_saved && g_m4u0_base) {
		writel_relaxed(g_m4u0_wrlen, g_m4u0_base + 0x054);
		writel_relaxed(g_m4u0_misc, g_m4u0_base + 0x048);
		writel_relaxed(g_m4u0_dcm, g_m4u0_base + 0x050);
		writel_relaxed(g_m4u0_ctrl, g_m4u0_base + 0x110);
		writel_relaxed(g_m4u0_vld_pa, g_m4u0_base + 0x118);
		writel_relaxed(g_m4u0_int0, g_m4u0_base + 0x120);
		writel_relaxed(g_m4u0_int_main, g_m4u0_base + 0x124);
		writel_relaxed(g_m4u0_ivrp, g_m4u0_base + 0x114);
		writel(g_m4u0_pt_base, g_m4u0_base + 0x000);
		writel_relaxed(BIT(0) | BIT(1), g_m4u0_base + 0x02c);
		writel(BIT(1), g_m4u0_base + 0x020);
		mb();
	}
}

static int chopin_dis_mtcmos_on(void)
{
	u32 val;
	int ret;

	if (!g_spm_base || !g_infra_base)
		return -ENODEV;
	if (chopin_dis_hw_is_on())
		return 0;

	writel((SPM_PROJECT_CODE << 16) | BIT(0), g_spm_base + POWERON_CONFIG_EN);
	writel(readl(g_spm_base + DIS_PWR_CON) | PWR_ON, g_spm_base + DIS_PWR_CON);
	writel(readl(g_spm_base + DIS_PWR_CON) | PWR_ON_2ND, g_spm_base + DIS_PWR_CON);

	ret = readl_poll_timeout_atomic(g_spm_base + PWR_STATUS, val,
					(val & DIS_PWR_STA_MASK) &&
					(readl(g_spm_base + PWR_STATUS_2ND) & DIS_PWR_STA_MASK),
					5, 20000);
	if (ret) {
		pr_err("chopin-drm: DIS MTCMOS power-on ack timeout\n");
		return ret;
	}

	writel(readl(g_spm_base + DIS_PWR_CON) & ~PWR_CLK_DIS, g_spm_base + DIS_PWR_CON);
	writel(readl(g_spm_base + DIS_PWR_CON) & ~PWR_ISO, g_spm_base + DIS_PWR_CON);
	writel(readl(g_spm_base + DIS_PWR_CON) | PWR_RST_B, g_spm_base + DIS_PWR_CON);
	writel(readl(g_spm_base + DIS_PWR_CON) & ~DIS_SRAM_PDN, g_spm_base + DIS_PWR_CON);

	ret = readl_poll_timeout_atomic(g_spm_base + DIS_PWR_CON, val,
					!(val & DIS_SRAM_PDN_ACK), 5, 20000);
	if (ret) {
		pr_err("chopin-drm: DIS SRAM power-on ack timeout\n");
		return ret;
	}

	/* Release bus protect in reverse order (step2 -> step1) */
	writel(dis_s2_en, g_infra_base + INFRA_PROT_CLR);
	writel(dis_s2_mm, g_infra_base + INFRA_PROT_MM_CLR);
	writel(dis_s2_sub, g_infra_base + INFRA_PROT_SUB_CLR);
	writel(dis_s1_mm, g_infra_base + INFRA_PROT_MM_CLR);

	/* Ungate MMSYS SMI dummy CGs (bits 19,23,27,31 of CG_CON1) */
	if (g_mmsys_base)
		writel(BIT(19) | BIT(23) | BIT(27) | BIT(31), g_mmsys_base + CG_CON1_CLR);

	chopin_dis_restore_mmu_smi();
	return 0;
}

static void chopin_dis_mtcmos_off(void)
{
	u32 prev_en, prev_mm, prev_sub, s1_0, s2_0, s2_1, s2_2, val;

	if (!g_spm_base || !g_infra_base)
		return;
	if (!chopin_dis_hw_is_on())
		return;
	/* DIS is the hardware parent of CAM_MAIN (BIT(23)); keep DIS on while camera is active */
	if ((readl(g_spm_base + PWR_STATUS) & BIT(23)) ||
	    (readl(g_spm_base + PWR_STATUS_2ND) & BIT(23)))
		return;

	chopin_dis_save_mmu_smi();

	/* Keep MMSYS SMI_COMMON/GALS/INFRA/IOMMU HWCGs (0x88880000) ungated during bus
	 * protection just like stock clk-mt6885-pg.c so step1/step2 SMI handshakes ACK.
	 * Snapshot pre-existing bus protection bits owned by other domains so rollback
	 * ONLY clears bits newly asserted by this DIS power-off attempt.
	 */
	prev_en = readl(g_infra_base + INFRA_PROT_EN);
	prev_mm = readl(g_infra_base + INFRA_PROT_MM);
	prev_sub = readl(g_infra_base + INFRA_PROT_SUB);
	s1_0 = DIS_PROT_STEP1_0_MASK & ~prev_mm;
	s2_0 = DIS_PROT_STEP2_0_MASK & ~prev_en;
	s2_1 = DIS_PROT_STEP2_1_MASK & ~(prev_mm | s1_0);
	s2_2 = DIS_PROT_STEP2_2_MASK & ~prev_sub;

	writel((SPM_PROJECT_CODE << 16) | BIT(0), g_spm_base + POWERON_CONFIG_EN);

	/* Step 1: isolate MM step1 */
	if (s1_0)
		writel(s1_0, g_infra_base + INFRA_PROT_MM_SET);
	if (readl_poll_timeout_atomic(g_infra_base + INFRA_PROT_MM_STA1, val,
				      (val & DIS_PROT_STEP1_0_MASK) == DIS_PROT_STEP1_0_MASK,
				      5, 20000)) {
		pr_warn("chopin-drm: DIS prot step1 timeout (sta=%x), aborting power-off\n", val);
		goto err_s1_0;
	}

	/* Step 2: isolate infra, MM step2, sub-infra VDNR */
	if (s2_0)
		writel(s2_0, g_infra_base + INFRA_PROT_SET);
	if (readl_poll_timeout_atomic(g_infra_base + INFRA_PROT_STA1, val,
				      (val & DIS_PROT_STEP2_0_MASK) == DIS_PROT_STEP2_0_MASK,
				      5, 20000)) {
		pr_warn("chopin-drm: DIS prot step2_0 timeout (sta=%x), rolling back\n", val);
		goto err_s2_0;
	}

	if (s2_1)
		writel(s2_1, g_infra_base + INFRA_PROT_MM_SET);
	if (readl_poll_timeout_atomic(g_infra_base + INFRA_PROT_MM_STA1, val,
				      (val & DIS_PROT_STEP2_1_MASK) == DIS_PROT_STEP2_1_MASK,
				      5, 20000)) {
		pr_warn("chopin-drm: DIS prot step2_1 timeout (sta=%x), rolling back\n", val);
		goto err_s2_1;
	}

	if (s2_2)
		writel(s2_2, g_infra_base + INFRA_PROT_SUB_SET);
	if (readl_poll_timeout_atomic(g_infra_base + INFRA_PROT_SUB_STA1, val,
				      (val & DIS_PROT_STEP2_2_MASK) == DIS_PROT_STEP2_2_MASK,
				      5, 20000)) {
		pr_warn("chopin-drm: DIS prot step2_2 timeout (sta=%x), rolling back\n", val);
		goto err_s2_2;
	}

	/* Includes pre-existing RAW-B/IMG2/IPE and VDEC isolation in
	 * prev_mm. Clearing full masks on resume would lose those votes. */
	dis_s1_mm = s1_0;
	dis_s2_en = s2_0;
	dis_s2_mm = s2_1;
	dis_s2_sub = s2_2;

	/* Power down DIS SRAM & MTCMOS */
	writel(readl(g_spm_base + DIS_PWR_CON) | DIS_SRAM_PDN, g_spm_base + DIS_PWR_CON);
	if (readl_poll_timeout_atomic(g_spm_base + DIS_PWR_CON, val,
				      (val & DIS_SRAM_PDN_ACK) == DIS_SRAM_PDN_ACK, 5, 20000)) {
		pr_warn("chopin-drm: DIS SRAM PDN timeout, attempting rollback\n");
		writel(readl(g_spm_base + DIS_PWR_CON) & ~DIS_SRAM_PDN, g_spm_base + DIS_PWR_CON);
		if (readl_poll_timeout_atomic(g_spm_base + DIS_PWR_CON, val,
					      !(val & DIS_SRAM_PDN_ACK), 5, 20000)) {
			pr_err("chopin-drm: DIS SRAM recovery timeout, keeping bus isolated\n");
			return;
		}
		goto err_s2_2;
	}

	writel(readl(g_spm_base + DIS_PWR_CON) | PWR_ISO, g_spm_base + DIS_PWR_CON);
	writel(readl(g_spm_base + DIS_PWR_CON) | PWR_CLK_DIS, g_spm_base + DIS_PWR_CON);
	writel(readl(g_spm_base + DIS_PWR_CON) & ~PWR_RST_B, g_spm_base + DIS_PWR_CON);
	writel(readl(g_spm_base + DIS_PWR_CON) & ~PWR_ON, g_spm_base + DIS_PWR_CON);
	writel(readl(g_spm_base + DIS_PWR_CON) & ~PWR_ON_2ND, g_spm_base + DIS_PWR_CON);

	if (readl_poll_timeout_atomic(g_spm_base + PWR_STATUS, val,
				      !(val & DIS_PWR_STA_MASK) &&
				      !(readl(g_spm_base + PWR_STATUS_2ND) & DIS_PWR_STA_MASK),
				      5, 20000))
		pr_err("chopin-drm: DIS MTCMOS power-off ACK timeout\n");
	return;

err_s2_2:
	if (s2_2)
		writel(s2_2, g_infra_base + INFRA_PROT_SUB_CLR);
err_s2_1:
	if (s2_1)
		writel(s2_1, g_infra_base + INFRA_PROT_MM_CLR);
err_s2_0:
	if (s2_0)
		writel(s2_0, g_infra_base + INFRA_PROT_CLR);
err_s1_0:
	if (s1_0)
		writel(s1_0, g_infra_base + INFRA_PROT_MM_CLR);
}

static bool g_scp_dis_wanted;

static int chopin_scp_dis_prepare(struct clk_hw *hw)
{
	int ret;

	mutex_lock(&g_dis_pwr_lock);
	g_scp_dis_wanted = true;
	ret = chopin_dis_mtcmos_on();
	if (ret)
		g_scp_dis_wanted = chopin_dis_hw_is_on();
	mutex_unlock(&g_dis_pwr_lock);
	return ret;
}

static void chopin_scp_dis_unprepare(struct clk_hw *hw)
{
	mutex_lock(&g_dis_pwr_lock);
	g_scp_dis_wanted = false;
	chopin_dis_mtcmos_off();
	mutex_unlock(&g_dis_pwr_lock);
}

/* Deferred DIS MTCMOS power-off on suspend: when the screen turned off earlier,
 * CAM_MAIN (BIT(23)) may still have been powered on until chopin-camera's
 * PM_SUSPEND_PREPARE (priority 0) tore down ISP/CAM. Run at priority -10 so DIS
 * powers off right after CAM, letting MDP/MMPLL/TVDPLL turn off for 26MHz off.
 */
static int chopin_dis_pm_notify(struct notifier_block *nb, unsigned long event, void *unused)
{
	if (event == PM_SUSPEND_PREPARE) {
		mutex_lock(&g_dis_pwr_lock);
		if (!g_scp_dis_wanted && chopin_dis_hw_is_on()) {
			chopin_dis_mtcmos_off();
			if (!chopin_dis_hw_is_on())
				pr_info("chopin-drm: deferred DIS MTCMOS powered off on suspend\n");
		}
		mutex_unlock(&g_dis_pwr_lock);
	}
	return NOTIFY_DONE;
}

static struct notifier_block g_dis_pm_nb = {
	.notifier_call = chopin_dis_pm_notify,
	.priority = -10,
};
static bool g_dis_pm_nb_registered;

static int chopin_scp_dis_is_prepared(struct clk_hw *hw)
{
	return chopin_dis_hw_is_on() ? 1 : 0;
}

static const struct clk_ops chopin_scp_dis_ops = {
	.prepare = chopin_scp_dis_prepare,
	.unprepare = chopin_scp_dis_unprepare,
	.is_prepared = chopin_scp_dis_is_prepared,
};

static struct clk_hw *chopin_scpsys_of_xlate(struct of_phandle_args *clkspec, void *data)
{
	if (clkspec->args_count >= 1 && clkspec->args[0] == SCP_SYS_DIS)
		return &g_scp_dis_hw;
	return ERR_PTR(-ENOENT);
}

/* ========================================================================
 * Part 3: Real SMI LARB0/LARB1 enable/disable + WRR port-6 weight=7
 * ======================================================================== */
static struct platform_device *g_larb_pdev[2];
static unsigned int g_larb_votes[2];
static void __iomem *g_larb_base[2];
static void __iomem *g_smi_common_base;
static DEFINE_MUTEX(g_smi_lock);

static void chopin_smi_lookup_larb(int larb_id)
{
	const char *compat;
	struct device_node *np;
	struct resource res;

	if (larb_id < 0 || larb_id > 1 || g_larb_pdev[larb_id])
		return;

	compat = (larb_id == 0) ? "mediatek,smi_larb0" : "mediatek,smi_larb1";
	np = of_find_compatible_node(NULL, NULL, compat);
	if (!np) {
		np = of_find_node_by_name(NULL, larb_id == 0 ? "smi_larb0" : "smi_larb1");
	}
	if (!np)
		return;

	g_larb_pdev[larb_id] = of_find_device_by_node(np);
	if (!g_larb_base[larb_id] && of_address_to_resource(np, 0, &res) == 0)
		g_larb_base[larb_id] = ioremap(res.start, resource_size(&res));
	of_node_put(np);
}

int chopin_disp_smi_enable(int larb_id, const char *user)
{
	static bool logged[2];
	int ret = 0, port;

	if (larb_id < 0 || larb_id > 1)
		return 0;

	mutex_lock(&g_smi_lock);
	chopin_smi_lookup_larb(larb_id);
	if (g_mmsys_base && chopin_dis_hw_is_on())
		writel(BIT(19) | BIT(23) | BIT(27) | BIT(31), g_mmsys_base + CG_CON1_CLR);
	if (!g_larb_pdev[larb_id] || !g_larb_base[larb_id] ||
	    !pm_runtime_enabled(&g_larb_pdev[larb_id]->dev)) {
		ret = -ENODEV;
		goto out;
	}
	ret = pm_runtime_resume_and_get(&g_larb_pdev[larb_id]->dev);
	if (ret < 0)
		goto out;
	g_larb_votes[larb_id]++;
	/* Enforce MT6885/MT6893 smi_conf.h WRR weight=7 on ports 5, 6, 7 */
	if (chopin_dis_hw_is_on()) {
		void __iomem *b = g_larb_base[larb_id];

		for (port = 5; port <= 7; port++)
			writel(7, b + 0x100 + 4 * port);
		if (!g_smi_common_base)
			g_smi_common_base = ioremap(0x1411f000UL, 0x500);
		if (g_smi_common_base) {
			writel(0xb, g_smi_common_base + 0x100);        /* SMI_L1LEN */
			writel(0x4514, g_smi_common_base + 0x220);     /* SMI_BUS_SEL */
			writel(0x0e100e10, g_smi_common_base + 0x234); /* SMI_M4U_TH */
			writel(0x0506090a, g_smi_common_base + 0x238); /* SMI_FIFO_TH1 */
			writel(0x0506090a, g_smi_common_base + 0x23c); /* SMI_FIFO_TH2 */
		}
		if (!logged[larb_id]) {
			void __iomem *sc = ioremap(0x1411f000UL, 0x300);
			void __iomem *tc = ioremap(0x10000000UL, 0x100);

			logged[larb_id] = true;
			pr_info("DRM L%d MMU p0/2/3/5/6/12=%08x/%08x/%08x/%08x/%08x/%08x\n",
				larb_id, readl(b + 0x380), readl(b + 0x388),
				readl(b + 0x38c), readl(b + 0x394),
				readl(b + 0x398), readl(b + 0x3b0));
			pr_info("DRM L%d OSTD5/6=%x/%x CG=%08x/%08x/%08x GREQ=%08x\n",
				larb_id, readl(b + 0x214), readl(b + 0x218),
				readl(g_mmsys_base + 0x100),
				readl(g_mmsys_base + 0x110),
				readl(g_mmsys_base + 0x1a0),
				readl(g_mmsys_base + 0x8dc));
			if (sc) {
				pr_info("DRM SMI_COMMON L1LEN=%08x BUS_SEL=%08x M4U_TH=%08x F1=%08x F2=%08x\n",
					readl(sc + 0x100), readl(sc + 0x220),
					readl(sc + 0x234), readl(sc + 0x238), readl(sc + 0x23c));
				iounmap(sc);
			}
			if (tc) {
				pr_info("DRM TOPCKGEN CLK_CFG_0(disp_sel)=%08x\n", readl(tc + 0x20));
				iounmap(tc);
			}
		}
	}
out:
	if (ret < 0)
		pr_err("DRM LARB%d runtime resume failed %d\n", larb_id, ret);
	mutex_unlock(&g_smi_lock);
	return ret;
}

int chopin_disp_smi_disable(int larb_id, const char *user)
{
	if (larb_id < 0 || larb_id > 1)
		return 0;

	mutex_lock(&g_smi_lock);
	if (g_larb_votes[larb_id]) {
		g_larb_votes[larb_id]--;
		pm_runtime_put_sync(&g_larb_pdev[larb_id]->dev);
	}
	mutex_unlock(&g_smi_lock);
	return 0;
}

/* ========================================================================
 * Part 4: leds-mtk-disp / mtk_leds_drv backlight notifier bridge
 * Coordinates cleanly with battery.c /sys/class/leds/lcd-backlight & LM36273
 * ======================================================================== */
static BLOCKING_NOTIFIER_HEAD(g_mtk_leds_notifier_list);
static int g_last_bl_level = 285;
struct led_conf_info led_conf_info;

int mtk_leds_register_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_register(&g_mtk_leds_notifier_list, nb);
}

int mtk_leds_unregister_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_unregister(&g_mtk_leds_notifier_list, nb);
}

static DEFINE_MUTEX(g_bl_cap_lock);
static unsigned int g_max_bl_level = 2047;

unsigned int chopin_disp_get_max_backlight(void)
{
	return READ_ONCE(g_max_bl_level);
}

int mt_leds_brightness_set(char *name, int bl_1024)
{
	int clamped;

	guard(mutex)(&g_bl_cap_lock);
	clamped = clamp_t(int, bl_1024, 0, (int)READ_ONCE(g_max_bl_level));
	g_last_bl_level = clamped;
	led_conf_info.level = clamped;
	led_conf_info.cdev.brightness = clamped;
	return lm36273_brightness_set(clamped);
}

int mt_leds_brightness_get(void)
{
	return READ_ONCE(g_last_bl_level);
}

int setMaxBrightness(char *name, int percent, bool enable)
{
	return 0;
}

int mt65xx_leds_brightness_set(enum mt65xx_led_type type, enum led_brightness level)
{
	if (type == MT65XX_LED_TYPE_LCD)
		return mt_leds_brightness_set("lcd-backlight", (int)level);
	return 0;
}

int backlight_brightness_set(int level)
{
	return mt_leds_brightness_set("lcd-backlight", level);
}

extern int lm36273_brightness_get(void);

int disp_bls_set_max_backlight(unsigned int level)
{
	unsigned int capped = clamp_t(unsigned int, level, 1U, 2047U);

	guard(mutex)(&g_bl_cap_lock);
	WRITE_ONCE(g_max_bl_level, capped);
	if (g_last_bl_level > (int)capped || lm36273_brightness_get() > (int)capped) {
		g_last_bl_level = (int)capped;
		led_conf_info.level = (int)capped;
		led_conf_info.cdev.brightness = capped;
		lm36273_brightness_set((int)capped);
	}
	return 0;
}
int disp_bls_set_backlight(int level_1024) { return mt_leds_brightness_set("lcd-backlight", level_1024); }
int enable_met_backlight_tag(void) { return 0; }
int output_met_backlight_tag(int level) { return 0; }

/* Real /sys/class/leds/lcd-backlight classdev bound to DT disp_leds node */
static struct led_classdev g_disp_lcd_led;
static bool g_disp_leds_drv_registered;

static int chopin_disp_led_set_blocking(struct led_classdev *cdev, enum led_brightness val)
{
	struct led_conf_info notify_conf;
	unsigned int level;
	int ret;

	scoped_guard(mutex, &g_bl_cap_lock) {
		level = min_t(unsigned int, (unsigned int)val, READ_ONCE(g_max_bl_level));
		g_last_bl_level = (int)level;
		led_conf_info.trans_bits = 11;
		led_conf_info.max_level = 2047;
		led_conf_info.level = (int)level;
		led_conf_info.cdev.max_brightness = 2047;
		led_conf_info.cdev.brightness = level;
		notify_conf = led_conf_info;
		ret = lm36273_brightness_set((int)level);
	}
	blocking_notifier_call_chain(&g_mtk_leds_notifier_list, 1, &notify_conf);
	return ret;
}

static enum led_brightness chopin_disp_led_get(struct led_classdev *cdev)
{
	return (enum led_brightness)g_last_bl_level;
}

static int chopin_disp_leds_probe(struct platform_device *pdev)
{
	int ret;

	g_disp_lcd_led.name = "lcd-backlight";
	g_disp_lcd_led.max_brightness = 2047;
	g_disp_lcd_led.brightness = g_last_bl_level;
	g_disp_lcd_led.brightness_set_blocking = chopin_disp_led_set_blocking;
	g_disp_lcd_led.brightness_get = chopin_disp_led_get;
	g_disp_lcd_led.flags = LED_RETAIN_AT_SHUTDOWN;
	led_conf_info.trans_bits = 11;
	led_conf_info.max_level = 2047;
	led_conf_info.level = g_last_bl_level;
	led_conf_info.cdev.max_brightness = 2047;
	led_conf_info.cdev.brightness = g_last_bl_level;
	ret = devm_led_classdev_register(&pdev->dev, &g_disp_lcd_led);
	if (ret)
		dev_err(&pdev->dev, "chopin-drm: failed to register lcd-backlight: %d\n", ret);
	else
		dev_info(&pdev->dev, "chopin-drm: registered /sys/class/leds/lcd-backlight (max=2047)\n");
	return ret;
}

static const struct of_device_id chopin_disp_leds_of_match[] = {
	{ .compatible = "mediatek,disp-leds" },
	{}
};

static int chopin_scpsys_probe(struct platform_device *pdev)
{
	dev_info(&pdev->dev, "chopin-drm: bound scpsys@10001000 for fw_devlink\n");
	return 0;
}

static const struct of_device_id chopin_scpsys_of_match[] = {
	{ .compatible = "mediatek,mt6885-scpsys" },
	{ .compatible = "mediatek,scpsys" },
	{}
};

static struct platform_driver chopin_scpsys_driver = {
	.probe = chopin_scpsys_probe,
	.driver = {
		.name = "chopin-scpsys",
		.of_match_table = chopin_scpsys_of_match,
	},
};
static bool g_scpsys_drv_registered;

static struct platform_driver chopin_disp_leds_driver = {
	.probe = chopin_disp_leds_probe,
	.driver = {
		.name = "disp_leds",
		.of_match_table = chopin_disp_leds_of_match,
	},
};

/* ========================================================================
 * Init / Exit: Register clock providers BEFORE DRM sub-drivers probe!
 * ======================================================================== */
static int g_mm_clks_registered;

int chopin_disp_clk_pwr_init(void)
{
	struct clk_init_data init = {};
	int i, ret;

	g_mm_clks_registered = 0;
	g_spm_base = ioremap(SPM_PA, 0x1000);
	g_infra_base = ioremap(INFRA_PA, 0x1000);
	g_mmsys_base = ioremap(MMSYS_PA, 0x1000);
	if (!g_spm_base || !g_infra_base || !g_mmsys_base) {
		pr_err("chopin-drm: failed to ioremap SPM/INFRA/MMSYS\n");
		chopin_disp_clk_pwr_exit();
		return -ENOMEM;
	}

	g_lk_disp_active = false;
	g_scp_dis_wanted = chopin_dis_hw_is_on();
	if (chopin_dis_hw_is_on()) {
		void __iomem *dsi0 = ioremap(0x1400e000UL, 0x100);

		if (dsi0) {
			u32 start = readl(dsi0 + 0x00);
			u32 mode = readl(dsi0 + 0x14);

			g_lk_disp_active = !!(start & BIT(0)) && !!(mode & 3);
			iounmap(dsi0);
			pr_info("chopin-drm: LK display handoff active=%d (dsi_start=0x%x mode=0x%x)\n",
				g_lk_disp_active, start, mode);
		}
	} else {
		pr_info("chopin-drm: LK display handoff active=0 (DIS MTCMOS off)\n");
	}

	/* 1. Register MMSYS (dispsys_config@14116000) CG clock provider */
	g_mmsys_np = of_find_compatible_node(NULL, NULL, "mediatek,dispsys_config");
	if (!g_mmsys_np)
		g_mmsys_np = of_find_compatible_node(NULL, NULL, "mediatek,mt6885-mmsys");

	if (g_mmsys_np) {
		g_mm_clk_data = kzalloc(struct_size(g_mm_clk_data, hws, MM_NR_CLK), GFP_KERNEL);
		g_mm_clks = kcalloc(ARRAY_SIZE(chopin_mm_gates), sizeof(*g_mm_clks), GFP_KERNEL);
		if (!g_mm_clk_data || !g_mm_clks) {
			pr_err("chopin-drm: OOM allocating MMSYS clocks\n");
			chopin_disp_clk_pwr_exit();
			return -ENOMEM;
		}
		g_mm_clk_data->num = MM_NR_CLK;
		for (i = 0; i < MM_NR_CLK; i++)
			g_mm_clk_data->hws[i] = ERR_PTR(-ENOENT);

		for (i = 0; i < ARRAY_SIZE(chopin_mm_gates); i++) {
			const struct chopin_mm_gate_desc *d = &chopin_mm_gates[i];
			struct clk_init_data cinit = {
				.name = d->name,
				.ops = &chopin_mm_cg_ops,
				.flags = CLK_IGNORE_UNUSED,
			};

			g_mm_clks[i].desc = d;
			g_mm_clks[i].hw.init = &cinit;
			ret = clk_hw_register(NULL, &g_mm_clks[i].hw);
			if (ret) {
				pr_err("chopin-drm: clk_hw_register(%s) failed: %d\n", d->name, ret);
				chopin_disp_clk_pwr_exit();
				return ret;
			}
			g_mm_clks_registered = i + 1;
			if (d->id < MM_NR_CLK)
				g_mm_clk_data->hws[d->id] = &g_mm_clks[i].hw;
		}

		ret = of_clk_add_hw_provider(g_mmsys_np, of_clk_hw_onecell_get, g_mm_clk_data);
		if (ret) {
			pr_err("chopin-drm: of_clk_add_hw_provider(dispsys_config) failed: %d\n", ret);
			chopin_disp_clk_pwr_exit();
			return ret;
		}
		g_mm_provider_added = true;
		pr_info("chopin-drm: registered %zu MMSYS CG clocks on %pOF (DIS_ON=%d)\n",
			ARRAY_SIZE(chopin_mm_gates), g_mmsys_np, chopin_dis_hw_is_on());
	} else {
		pr_warn("chopin-drm: dispsys_config DT node not found for MMSYS clocks\n");
	}

	/* 2. Register SCP_SYS_DIS MTCMOS clock provider on scpsys@10001000 */
	g_scpsys_np = of_find_compatible_node(NULL, NULL, "mediatek,mt6885-scpsys");
	if (!g_scpsys_np)
		g_scpsys_np = of_find_compatible_node(NULL, NULL, "mediatek,scpsys");
	if (!g_scpsys_np)
		g_scpsys_np = of_find_node_by_name(NULL, "scpsys");
	if (g_scpsys_np) {
		init.name = "scp_sys_dis";
		init.ops = &chopin_scp_dis_ops;
		init.flags = CLK_IGNORE_UNUSED;
		g_scp_dis_hw.init = &init;
		ret = clk_hw_register(NULL, &g_scp_dis_hw);
		if (ret) {
			pr_err("chopin-drm: failed to register scp_sys_dis clk: %d\n", ret);
			chopin_disp_clk_pwr_exit();
			return ret;
		}
		g_scp_dis_registered = true;
		ret = of_clk_add_hw_provider(g_scpsys_np, chopin_scpsys_of_xlate, NULL);
		if (ret) {
			pr_warn("chopin-drm: scpsys provider add returned %d (may already exist)\n", ret);
		} else {
			g_scp_provider_added = true;
			pr_info("chopin-drm: registered SCP_SYS_DIS MTCMOS provider on %pOF\n", g_scpsys_np);
			/* Only advertise scpsys readiness once provider registration succeeded. */
			fwnode_dev_initialized(&g_scpsys_np->fwnode, true);
			if (platform_driver_register(&chopin_scpsys_driver) == 0)
				g_scpsys_drv_registered = true;
		}
	}

	if (platform_driver_register(&chopin_disp_leds_driver) == 0)
		g_disp_leds_drv_registered = true;

	if (register_pm_notifier(&g_dis_pm_nb) == 0)
		g_dis_pm_nb_registered = true;

	return 0;
}

void chopin_disp_clk_pwr_exit(void)
{
	int i;

	if (g_dis_pm_nb_registered) {
		unregister_pm_notifier(&g_dis_pm_nb);
		g_dis_pm_nb_registered = false;
	}
	if (g_disp_leds_drv_registered) {
		platform_driver_unregister(&chopin_disp_leds_driver);
		g_disp_leds_drv_registered = false;
	}
	if (g_scpsys_drv_registered) {
		platform_driver_unregister(&chopin_scpsys_driver);
		g_scpsys_drv_registered = false;
	}

	if (g_scp_provider_added && g_scpsys_np) {
		of_clk_del_provider(g_scpsys_np);
		g_scp_provider_added = false;
	}
	if (g_scp_dis_registered) {
		clk_hw_unregister(&g_scp_dis_hw);
		g_scp_dis_registered = false;
	}
	of_node_put(g_scpsys_np);
	g_scpsys_np = NULL;

	if (g_mm_provider_added && g_mmsys_np) {
		of_clk_del_provider(g_mmsys_np);
		g_mm_provider_added = false;
	}
	if (g_mm_clks) {
		for (i = 0; i < g_mm_clks_registered; i++)
			clk_hw_unregister(&g_mm_clks[i].hw);
		g_mm_clks_registered = 0;
		kfree(g_mm_clks);
		g_mm_clks = NULL;
	}
	kfree(g_mm_clk_data);
	g_mm_clk_data = NULL;
	of_node_put(g_mmsys_np);
	g_mmsys_np = NULL;

	for (i = 0; i < 2; i++) {
		if (g_larb_base[i]) {
			iounmap(g_larb_base[i]);
			g_larb_base[i] = NULL;
		}
		if (g_larb_pdev[i]) {
			put_device(&g_larb_pdev[i]->dev);
			g_larb_pdev[i] = NULL;
		}
	}
	if (g_mmsys_base) { iounmap(g_mmsys_base); g_mmsys_base = NULL; }
	if (g_infra_base) { iounmap(g_infra_base); g_infra_base = NULL; }
	if (g_spm_base) { iounmap(g_spm_base); g_spm_base = NULL; }
}

void chopin_quiesce_lk_dma(void)
{
	static const phys_addr_t ovl_pas[] = {
		0x14000000UL, 0x14001000UL, 0x14002000UL,
		0x14100000UL, 0x14101000UL, 0x14102000UL,
	};
	static const phys_addr_t pm_pas[] = { 0x1400d000UL, 0x1410d000UL };
	int i;

	if (!chopin_dis_hw_is_on())
		return;
	for (i = 0; i < ARRAY_SIZE(ovl_pas); i++) {
		void __iomem *reg = ioremap(ovl_pas[i], 0x100);
		if (reg) {
			u32 src = readl(reg + 0x02c);
			if (src) {
				pr_info("chopin-drm: quiescing LK OVL@0x%llx (SRC_CON=0x%x -> 0)\n",
					(unsigned long long)ovl_pas[i], src);
				writel(0, reg + 0x02c);
			}
			iounmap(reg);
		}
	}
	for (i = 0; i < ARRAY_SIZE(pm_pas); i++) {
		void __iomem *reg = ioremap(pm_pas[i], 0x100);
		if (reg) {
			u32 cfg = readl(reg + 0x020);
			if (!(cfg & BIT(0))) {
				pr_info("chopin-drm: setting LK POSTMASK@0x%llx relay mode (CFG=0x%x)\n",
					(unsigned long long)pm_pas[i], cfg);
				writel(cfg | BIT(0), reg + 0x020);
			}
			iounmap(reg);
		}
	}
	/* Wait 25ms (~3 frames @ 120Hz) for OVL/POSTMASK shadow regs to latch & drain PA reads */
	msleep(25);
}
