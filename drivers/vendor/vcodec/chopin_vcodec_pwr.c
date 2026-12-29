// SPDX-License-Identifier: GPL-2.0-only
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include "chopin_vcodec_compat.h"

#define TOPCKGEN_PA		0x10000000UL
#define SPM_PA			0x10006000UL
#define INFRA_PA		0x10001000UL
#define VDEC_GCON_PA		0x1602f000UL
#define VDEC_SOC_GCON_PA	0x1600f000UL
#define VENC_GCON_PA		0x17000000UL
#define VENC_C1_GCON_PA		0x17800000UL
#define LARB4_PA		0x1602e000UL
#define LARB5_PA		0x1600d000UL
#define LARB7_PA		0x17010000UL
#define LARB8_PA		0x17810000UL
#define SMI_LARB_NONSEC_CON(p)	(0x380 + ((p) * 4))
#define VCODEC_MMU_REGION1	0x5501U /* F_MMU_EN | BANK_SEL(1) */

/* MT6893 TOPCKGEN (4.14 clk-mt6885.c): venc_sel=CLK_CFG_13[31:24] (upd1 bit 24,
 * parent 11 = mainpll_d4), vdec_sel=CLK_CFG_14[7:0] (upd1 bit 25, parent 13 =
 * mainpll_d4), vdec_lat_sel=CLK_CFG_14[15:8] (upd1 bit 26, parent 13 = mainpll_d4).
 */
#define CLK_CFG_UPDATE1		0x008
#define CLK_CFG_13_SET		0x0e4
#define CLK_CFG_13_CLR		0x0e8
#define CLK_CFG_14_SET		0x0f4
#define CLK_CFG_14_CLR		0x0f8
#define TOP_MUX_VENC_UPD	BIT(24)
#define TOP_MUX_VDEC_UPD	BIT(25)
#define TOP_MUX_VDEC_LAT_UPD	BIT(26)

#define POWERON_CONFIG_EN	0x0000
#define PWR_STATUS		0x016c
#define PWR_STATUS_2ND		0x0170
#define VDE_PWR_CON		0x033c
#define VDE2_PWR_CON		0x0340
#define VEN_PWR_CON		0x0344
#define VEN_CORE1_PWR_CON	0x0348
#define DIS_PWR_STA_BIT		BIT(20)

#define SPM_PROJECT_CODE	0x0b16U
#define PWR_RST_B		BIT(0)
#define PWR_ISO			BIT(1)
#define PWR_ON			BIT(2)
#define PWR_ON_2ND		BIT(3)
#define PWR_CLK_DIS		BIT(4)

#define PROT_MM_SET		0x02d4
#define PROT_MM_CLR		0x02d8
#define PROT_MM_STA1		0x02ec
#define PROT_MM2_SET		0x0dcc
#define PROT_MM2_CLR		0x0dd0
#define PROT_MM2_STA1		0x0dd8

/* The CCF provider belongs to DRM. Both codecs use both M4Us (LAT/CORE
 * and VEN/VEN_C1). Vote DIS before resuming any SMI supplier, including
 * when no CRTC is enabled. Only DMA depends on this provider.
 */
#define SCP_SYS_DIS 20
static struct clk *codec_dis;
static unsigned int dma_users;

static struct clk *codec_dis_get(void)
{
	struct of_phandle_args spec = { .args_count = 1, .args = { SCP_SYS_DIS } };
	struct clk *clk;

	spec.np = of_find_compatible_node(NULL, NULL, "mediatek,mt6885-scpsys");
	if (!spec.np)
		spec.np = of_find_compatible_node(NULL, NULL, "mediatek,scpsys");
	if (!spec.np)
		return ERR_PTR(-ENODEV);
	clk = of_clk_get_from_provider(&spec);
	of_node_put(spec.np);
	return clk;
}

/* mtk_iommu links only the primary LARB named by the DMA fwspec.
 * LAT and VEN_C1 also use the opposite SMI common/M4U. A managed
 * DL_FLAG_PM_RUNTIME link can immediately resume its supplier during
 * probe. SMI enables runtime PM only after that M4U binds the LARB.
 */
int chopin_codec_link_larb(struct device *dev, u32 id)
{
	struct device_node *np;
	struct platform_device *larb;
	struct device_link *link;
	u32 index;

	for_each_compatible_node(np, NULL, "mediatek,mt6893-smi-larb") {
		if (of_property_read_u32(np, "mediatek,larb-id", &index) || index != id)
			continue;
		larb = of_find_device_by_node(np);
		of_node_put(np);
		if (!larb)
			return -EPROBE_DEFER;
		if (!device_is_bound(&larb->dev) || !pm_runtime_enabled(&larb->dev)) {
			put_device(&larb->dev);
			return -EPROBE_DEFER;
		}
		link = device_link_add(dev, &larb->dev,
				       DL_FLAG_PM_RUNTIME | DL_FLAG_AUTOREMOVE_CONSUMER);
		put_device(&larb->dev);
		return link ? 0 : -EINVAL;
	}
	return -ENODEV;
}

/* Serialized with ISP suspend admission and power transitions. A queue
 * owns one vote, and each hardware lock owns an independent vote because
 * header parsing can precede STREAMON and jobs can outlive STREAMOFF.
 */
int chopin_codec_dma_get(struct device *dev)
{
	int ret;

	if (!iommu_get_domain_for_dev(dev))
		return -ENODEV;
	guard(mutex)(chopin_bus_codec_transition_mutex());
	ret = chopin_codec_prepare_mm();
	if (ret && ret != -EHOSTDOWN)
		return ret;
	if (!dma_users) {
		codec_dis = codec_dis_get();
		if (IS_ERR(codec_dis))
			return PTR_ERR(codec_dis);
		ret = clk_prepare_enable(codec_dis);
		if (ret)
			goto put_clk;
	}
	ret = chopin_codec_prepare_mm();
	if (!ret)
		ret = pm_runtime_resume_and_get(dev);
	if (!ret) {
		dma_users++;
		return 0;
	}
	if (dma_users)
		return ret;
	clk_disable_unprepare(codec_dis);
put_clk:
	clk_put(codec_dis);
	return ret;
}

void chopin_codec_dma_put(struct device *dev)
{
	guard(mutex)(chopin_bus_codec_transition_mutex());
	pm_runtime_put_sync(dev);
	if (!--dma_users) {
		clk_disable_unprepare(codec_dis);
		clk_put(codec_dis);
	}
}

int chopin_codec_prepare_streaming(struct vb2_queue *q)
{
	return chopin_codec_dma_get(q->dev);
}

void chopin_codec_unprepare_streaming(struct vb2_queue *q)
{
	chopin_codec_dma_put(q->dev);
}

static DEFINE_MUTEX(vcodec_pwr_lock);

static void __iomem *vc_top, *vc_spm, *vc_infra;
static void __iomem *vc_vdec_gcon, *vc_vdec_soc_gcon, *vc_venc_gcon, *vc_venc_c1_gcon;
static void __iomem *vc_larb4, *vc_larb5, *vc_larb7, *vc_larb8;
static int core_ref, lat_ref, ven_ref, ven1_ref;

static int vc_map_bases(void)
{
	if (!vc_top)
		vc_top = ioremap(TOPCKGEN_PA, 0x1000);
	if (!vc_spm)
		vc_spm = ioremap(SPM_PA, 0x1000);
	if (!vc_infra)
		vc_infra = ioremap(INFRA_PA, 0x1000);
	if (!vc_vdec_gcon)
		vc_vdec_gcon = ioremap(VDEC_GCON_PA, 0x1000);
	if (!vc_vdec_soc_gcon)
		vc_vdec_soc_gcon = ioremap(VDEC_SOC_GCON_PA, 0x1000);
	if (!vc_venc_gcon)
		vc_venc_gcon = ioremap(VENC_GCON_PA, 0x1000);
	if (!vc_venc_c1_gcon)
		vc_venc_c1_gcon = ioremap(VENC_C1_GCON_PA, 0x1000);
	if (!vc_larb4)
		vc_larb4 = ioremap(LARB4_PA, 0x1000);
	if (!vc_larb5)
		vc_larb5 = ioremap(LARB5_PA, 0x1000);
	if (!vc_larb7)
		vc_larb7 = ioremap(LARB7_PA, 0x1000);
	if (!vc_larb8)
		vc_larb8 = ioremap(LARB8_PA, 0x1000);
	return vc_top && vc_spm && vc_infra && vc_vdec_gcon && vc_vdec_soc_gcon &&
	       vc_venc_gcon && vc_venc_c1_gcon &&
	       vc_larb4 && vc_larb5 && vc_larb7 && vc_larb8 ? 0 : -ENOMEM;
}

static void vc_topck_vdec(bool on)
{
	if (on) {
		writel(0x0000ffffU, vc_top + CLK_CFG_14_CLR);
		writel((13U << 8) | 13U, vc_top + CLK_CFG_14_SET);
	} else {
		writel(BIT(7) | BIT(15), vc_top + CLK_CFG_14_SET);
	}
	writel(TOP_MUX_VDEC_UPD | TOP_MUX_VDEC_LAT_UPD, vc_top + CLK_CFG_UPDATE1);
	mb();
	udelay(10);
}

static void vc_topck_venc(bool on)
{
	if (on) {
		writel(0xff000000U, vc_top + CLK_CFG_13_CLR);
		writel(11U << 24, vc_top + CLK_CFG_13_SET);
	} else {
		writel(BIT(31), vc_top + CLK_CFG_13_SET);
	}
	writel(TOP_MUX_VENC_UPD, vc_top + CLK_CFG_UPDATE1);
	mb();
	udelay(10);
}

static int vc_mtcmos_on(u32 pwr_ofs, u32 sta_mask,
			u32 mm1_s1, u32 mm1_s2, u32 mm2_s1, u32 mm2_s2)
{
	u32 val;
	int ret;

	writel((SPM_PROJECT_CODE << 16) | BIT(0), vc_spm + POWERON_CONFIG_EN);
	writel(readl(vc_spm + pwr_ofs) | PWR_ON, vc_spm + pwr_ofs);
	writel(readl(vc_spm + pwr_ofs) | PWR_ON_2ND, vc_spm + pwr_ofs);
	ret = readl_poll_timeout_atomic(vc_spm + PWR_STATUS, val,
					(val & sta_mask) == sta_mask, 5, 20000);
	if (ret)
		return ret;
	ret = readl_poll_timeout_atomic(vc_spm + PWR_STATUS_2ND, val,
					(val & sta_mask) == sta_mask, 5, 20000);
	if (ret)
		return ret;
	writel(readl(vc_spm + pwr_ofs) & ~PWR_CLK_DIS, vc_spm + pwr_ofs);
	writel(readl(vc_spm + pwr_ofs) & ~PWR_ISO, vc_spm + pwr_ofs);
	writel(readl(vc_spm + pwr_ofs) | PWR_RST_B, vc_spm + pwr_ofs);
	writel(readl(vc_spm + pwr_ofs) & ~BIT(8), vc_spm + pwr_ofs);
	ret = readl_poll_timeout_atomic(vc_spm + pwr_ofs, val,
					!(val & BIT(12)), 5, 20000);
	if (ret)
		return ret;
	if (mm1_s2)
		writel(mm1_s2, vc_infra + PROT_MM_CLR);
	if (mm2_s2)
		writel(mm2_s2, vc_infra + PROT_MM2_CLR);
	if (mm1_s1)
		writel(mm1_s1, vc_infra + PROT_MM_CLR);
	if (mm2_s1)
		writel(mm2_s1, vc_infra + PROT_MM2_CLR);
	mb();
	return 0;
}

static void vc_mtcmos_off(u32 pwr_ofs, u32 sta_mask,
			  u32 mm1_s1, u32 mm1_s2, u32 mm2_s1, u32 mm2_s2)
{
	u32 val;

	writel((SPM_PROJECT_CODE << 16) | BIT(0), vc_spm + POWERON_CONFIG_EN);
	if (mm1_s1) {
		writel(mm1_s1, vc_infra + PROT_MM_SET);
		readl_poll_timeout_atomic(vc_infra + PROT_MM_STA1, val, (val & mm1_s1) == mm1_s1, 5, 20000);
	}
	if (mm2_s1) {
		writel(mm2_s1, vc_infra + PROT_MM2_SET);
		readl_poll_timeout_atomic(vc_infra + PROT_MM2_STA1, val, (val & mm2_s1) == mm2_s1, 5, 20000);
	}
	if (mm1_s2) {
		writel(mm1_s2, vc_infra + PROT_MM_SET);
		readl_poll_timeout_atomic(vc_infra + PROT_MM_STA1, val, (val & mm1_s2) == mm1_s2, 5, 20000);
	}
	if (mm2_s2) {
		writel(mm2_s2, vc_infra + PROT_MM2_SET);
		readl_poll_timeout_atomic(vc_infra + PROT_MM2_STA1, val, (val & mm2_s2) == mm2_s2, 5, 20000);
	}
	writel(readl(vc_spm + pwr_ofs) | BIT(8), vc_spm + pwr_ofs);
	readl_poll_timeout_atomic(vc_spm + pwr_ofs, val, (val & BIT(12)) == BIT(12), 5, 20000);
	writel(readl(vc_spm + pwr_ofs) | PWR_ISO, vc_spm + pwr_ofs);
	writel(readl(vc_spm + pwr_ofs) | PWR_CLK_DIS, vc_spm + pwr_ofs);
	writel(readl(vc_spm + pwr_ofs) & ~PWR_RST_B, vc_spm + pwr_ofs);
	writel(readl(vc_spm + pwr_ofs) & ~PWR_ON, vc_spm + pwr_ofs);
	writel(readl(vc_spm + pwr_ofs) & ~PWR_ON_2ND, vc_spm + pwr_ofs);
	readl_poll_timeout_atomic(vc_spm + PWR_STATUS, val, !(val & sta_mask), 5, 20000);
}

static void vc_larb_enable_mmu_r1(void __iomem *base, int ports)
{
	int p;

	if (!base)
		return;
	for (p = 0; p < ports; p++) {
		u32 reg = readl_relaxed(base + SMI_LARB_NONSEC_CON(p));

		reg = (reg & ~0xff00U) | VCODEC_MMU_REGION1;
		writel(reg, base + SMI_LARB_NONSEC_CON(p));
	}
}

int chopin_vcodec_smi_enable(int larb_id, const char *user)
{
	int ret = 0;

	guard(mutex)(&vcodec_pwr_lock);
	if (vc_map_bases())
		return -ENOMEM;
	if (!(readl(vc_spm + PWR_STATUS) & DIS_PWR_STA_BIT)) {
		pr_warn_ratelimited("chopin-vcodec: DISP off during larb%d enable (%s)\n",
				    larb_id, user ?: "?");
		return -EAGAIN;
	}
	switch (larb_id) {
	case SMI_LARB4:
	case SMI_LARB5:
		/* clk-mt6885-pg: VDE is SOC/LAT (0x1600f000), VDE2 is CORE
		 * (0x1602f000). Both require vdec_sel/vdec_lat_sel ungated first.
		 */
		if (!core_ref && !lat_ref) {
			vc_topck_vdec(true);
			ret = vc_mtcmos_on(VDE_PWR_CON, BIT(15), BIT(24), BIT(25), 0, 0);
			if (ret) {
				pr_err("chopin-vcodec: VDE MTCMOS timeout (%d)\n", ret);
				/* Undo a partial power-on before gating its source. */
				vc_mtcmos_off(VDE_PWR_CON, BIT(15), BIT(24), BIT(25), 0, 0);
				vc_topck_vdec(false);
				return ret;
			}
			writel(0x111, vc_vdec_soc_gcon);
			writel(0x1, vc_vdec_soc_gcon + 0x008);
			writel(0x111, vc_vdec_soc_gcon + 0x200);
			vc_larb_enable_mmu_r1(vc_larb5, 8);
		}
		if (larb_id == SMI_LARB5) {
			lat_ref++;
		} else if (++core_ref == 1) {
			ret = vc_mtcmos_on(VDE2_PWR_CON, BIT(16), 0, 0, BIT(6), BIT(7));
			if (ret) {
				pr_err("chopin-vcodec: VDE2 MTCMOS timeout (%d)\n", ret);
				vc_mtcmos_off(VDE2_PWR_CON, BIT(16), 0, 0, BIT(6), BIT(7));
				core_ref--;
				if (!lat_ref) {
					vc_mtcmos_off(VDE_PWR_CON, BIT(15), BIT(24), BIT(25), 0, 0);
					vc_topck_vdec(false);
				}
				return ret;
			}
			writel(0x111, vc_vdec_gcon);
			writel(0x1, vc_vdec_gcon + 0x008);
			writel(0x111, vc_vdec_gcon + 0x200);
			vc_larb_enable_mmu_r1(vc_larb4, 11);
		}
		break;
	case SMI_LARB7:
		if (!ven_ref && !ven1_ref)
			vc_topck_venc(true);
		if (++ven_ref == 1) {
			ret = vc_mtcmos_on(VEN_PWR_CON, BIT(17), BIT(26), BIT(27), BIT(0), BIT(1));
			if (ret) {
				pr_err("chopin-vcodec: VEN MTCMOS timeout (%d)\n", ret);
				vc_mtcmos_off(VEN_PWR_CON, BIT(17), BIT(26), BIT(27), BIT(0), BIT(1));
				ven_ref--;
				if (!ven1_ref)
					vc_topck_venc(false);
				return ret;
			}
			writel(0xffffffffU, vc_venc_gcon + 0x004);
			vc_larb_enable_mmu_r1(vc_larb7, 27);
		}
		break;
	case SMI_LARB8:
		if (!ven_ref && !ven1_ref)
			vc_topck_venc(true);
		if (++ven1_ref == 1) {
			ret = vc_mtcmos_on(VEN_CORE1_PWR_CON, BIT(18),
					   BIT(28) | BIT(30), BIT(29) | BIT(31), 0, 0);
			if (ret) {
				pr_err("chopin-vcodec: VEN_C1 MTCMOS timeout (%d)\n", ret);
				vc_mtcmos_off(VEN_CORE1_PWR_CON, BIT(18), BIT(28) | BIT(30), BIT(29) | BIT(31), 0, 0);
				ven1_ref--;
				if (!ven_ref)
					vc_topck_venc(false);
				return ret;
			}
			writel(0xffffffffU, vc_venc_c1_gcon + 0x004);
			vc_larb_enable_mmu_r1(vc_larb8, 27);
		}
		break;
	}
	return 0;
}

int chopin_vcodec_smi_disable(int larb_id, const char *user)
{
	guard(mutex)(&vcodec_pwr_lock);
	if (!vc_spm || !vc_infra || !vc_top)
		return 0;
	switch (larb_id) {
	case SMI_LARB4:
	case SMI_LARB5:
		if (larb_id == SMI_LARB4) {
			if (!core_ref)
				return -EINVAL;
			if (!--core_ref)
				vc_mtcmos_off(VDE2_PWR_CON, BIT(16), 0, 0, BIT(6), BIT(7));
		} else {
			if (!lat_ref)
				return -EINVAL;
			lat_ref--;
		}
		if (!core_ref && !lat_ref) {
			vc_mtcmos_off(VDE_PWR_CON, BIT(15), BIT(24), BIT(25), 0, 0);
			vc_topck_vdec(false);
		}
		break;
	case SMI_LARB7:
		if (ven_ref > 0 && --ven_ref == 0) {
			vc_mtcmos_off(VEN_PWR_CON, BIT(17), BIT(26), BIT(27), BIT(0), BIT(1));
			if (!ven1_ref)
				vc_topck_venc(false);
		}
		break;
	case SMI_LARB8:
		if (ven1_ref > 0 && --ven1_ref == 0) {
			vc_mtcmos_off(VEN_CORE1_PWR_CON, BIT(18),
				      BIT(28) | BIT(30), BIT(29) | BIT(31), 0, 0);
			if (!ven_ref)
				vc_topck_venc(false);
		}
		break;
	}
	return 0;
}

/* Cycle-free 4-clock provider on vdec_gcon@1602f000 so upstream mtk-smi
 * powers VDE/VDE2/VEN/VEN_C1 MTCMOS safely whenever LARB 4/5/7/8 resumes.
 */
struct vc_larb_clk {
	struct clk_hw hw;
	int larb_id;
	bool ccf_vote;
};

static int vc_larb_clk_prepare(struct clk_hw *hw)
{
	struct vc_larb_clk *c = container_of(hw, struct vc_larb_clk, hw);
	int ret;

	ret = chopin_vcodec_smi_enable(c->larb_id, "smi-clk");
	if (!ret)
		c->ccf_vote = true;
	return ret;
}

static void vc_larb_clk_unprepare(struct clk_hw *hw)
{
	struct vc_larb_clk *c = container_of(hw, struct vc_larb_clk, hw);

	/* CCF serializes prepare/unprepare. A direct codec vote can make
	 * is_prepared true during cleanup but belongs to the codec alone.
	 */
	if (c->ccf_vote) {
		c->ccf_vote = false;
		chopin_vcodec_smi_disable(c->larb_id, "smi-clk");
	}
}

static int vc_larb_clk_is_prepared(struct clk_hw *hw)
{
	struct vc_larb_clk *c = container_of(hw, struct vc_larb_clk, hw);

	guard(mutex)(&vcodec_pwr_lock);
	switch (c->larb_id) {
	case SMI_LARB4:
		return core_ref != 0;
	case SMI_LARB5:
		return lat_ref != 0;
	case SMI_LARB7:
		return ven_ref != 0;
	case SMI_LARB8:
		return ven1_ref != 0;
	default:
		return 0;
	}
}

static const struct clk_ops vc_larb_clk_ops = {
	.prepare = vc_larb_clk_prepare,
	.unprepare = vc_larb_clk_unprepare,
	.is_prepared = vc_larb_clk_is_prepared,
};

static int chopin_vcodec_clk_probe(struct platform_device *pdev)
{
	static const struct {
		const char *name;
		int larb_id;
	} defs[4] = {
		{ "chopin-vdec-larb4", SMI_LARB4 },
		{ "chopin-vdec-larb5", SMI_LARB5 },
		{ "chopin-venc-larb7", SMI_LARB7 },
		{ "chopin-venc-larb8", SMI_LARB8 },
	};
	struct clk_hw_onecell_data *data;
	struct vc_larb_clk *clks;
	int i, ret;

	data = devm_kzalloc(&pdev->dev, struct_size(data, hws, 4), GFP_KERNEL);
	clks = devm_kcalloc(&pdev->dev, 4, sizeof(*clks), GFP_KERNEL);
	if (!data || !clks)
		return -ENOMEM;
	data->num = 4;
	for (i = 0; i < 4; i++) {
		struct clk_init_data init = {
			.name = defs[i].name,
			.ops = &vc_larb_clk_ops,
		};

		clks[i].larb_id = defs[i].larb_id;
		clks[i].hw.init = &init;
		ret = devm_clk_hw_register(&pdev->dev, &clks[i].hw);
		if (ret)
			return ret;
		data->hws[i] = &clks[i].hw;
	}
	ret = devm_of_clk_add_hw_provider(&pdev->dev, of_clk_hw_onecell_get, data);
	if (ret)
		return ret;
	dev_info(&pdev->dev, "registered 4 VCodec SMI LARB MTCMOS clocks\n");
	return 0;
}

static const struct of_device_id chopin_vcodec_clk_ids[] = {
	{ .compatible = "xiaomi,chopin-vcodec-clk" },
	{}
};

struct platform_driver chopin_vcodec_clk_driver = {
	.probe = chopin_vcodec_clk_probe,
	.driver = {
		.name = "chopin-vcodec-clk",
		.of_match_table = chopin_vcodec_clk_ids,
		.probe_type = PROBE_FORCE_SYNCHRONOUS,
	},
};
