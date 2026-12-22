/* SPDX-License-Identifier: GPL-2.0-only */
/* K10A camera memory paths, no control of display clocks. */
#ifndef CHOPIN_CAM_MDP_H
#define CHOPIN_CAM_MDP_H
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/dma-mapping.h>
#include <linux/iommu.h>
#include <linux/of_platform.h>
#include <linux/pm_runtime.h>
#include <linux/chopin-disp-bus.h>

enum k10a_clock_id {
	MDP_APB, MDP_SMI1, MDP_SMI2, MDP_GALS, CAM_APB, CAM_LARB13, K10A_GATE_COUNT,
	RAW_A_APB = K10A_GATE_COUNT, RAW_A_SMI, RAW_C_APB, RAW_C_SMI,
	RAW_B_APB, RAW_B_SMI, CAM14_APB, CAM14_SMI,
	DISP_INFRA, DISP_SMI, DISP_GALS, DISP_MMU, K10A_MDP_CLOCKS,
	IMG1_APB = K10A_MDP_CLOCKS, IMG1_LARB, IMG2_APB, IMG2_LARB,
	IPE_APB, IPE_LARB, K10A_CAMERA_CLOCKS
};

struct cam_gate {
	struct clk_hw hw;
	struct clk *clk;
	struct cam_mdp *mdp;
	void __iomem *reg;
	u32 index, mask;
	bool owned, voting;
};

struct cam_mdp {
	struct receiver *r;
	struct cam_gate gates[K10A_CAMERA_CLOCKS];
	struct mutex gate_lock;
	void __iomem *mdp, *common, *iommu, *larb, *display;
	void __iomem *image_cg[3];
	struct platform_device *post[3];
	struct platform_device **raw_clients;
	struct platform_device **controller_clients;
	u32 post_refs;
	struct platform_device *endpoint;
	bool allowed, inspected, bound, test_ok, pm_on, gate_fault;
	int last, probe_result;
	u32 geometry, probes;
	u32 stage, enabled, before[3], after[3], protection[4], bus, ctl, irq, port;
	u32 tvd_khz, preexisting, tests, maps, pages;
};

static u32 tvd_rate_khz(struct cam *cam)
{
	u32 word = readl(cam->pll + 0x384);
	u32 post = FIELD_GET(GENMASK(26, 24), word);

	if (!(readl(cam->pll + 0x380) & 1) || post > 4)
		return 0;
	return ((word & GENMASK(21, 0)) * 26000ULL) >> (14 + post);
}

/* VDE/VDE2/VEN/VEN_CORE1 are sibling MTCMOS domains managed by chopin_vcodec.
 * When any of them is powered OFF (PWR_CON & 0x111f == 0x1112), its own
 * INFRA_TOPAXI_PROTECTEN_MM / MM_2 bits are legitimately asserted.
 */
static u32 chopin_vcodec_mm_mask(struct receiver *r)
{
	u32 mask = 0;

	if ((readl(r->spm + 0x33c) & 0x111f) == 0x1112)
		mask |= BIT(24) | BIT(25);
	if ((readl(r->spm + 0x344) & 0x111f) == 0x1112)
		mask |= BIT(26) | BIT(27);
	if ((readl(r->spm + 0x348) & 0x111f) == 0x1112)
		mask |= GENMASK(31, 28);
	return mask;
}

static u32 chopin_vcodec_mm2_mask(struct receiver *r)
{
	u32 mask = 0;

	if ((readl(r->spm + 0x344) & 0x111f) == 0x1112)
		mask |= BIT(0) | BIT(1);
	if ((readl(r->spm + 0x340) & 0x111f) == 0x1112)
		mask |= BIT(6) | BIT(7);
	return mask;
}

/* The board stays in the LK clock profile. Never change a parent PLL
 * or touch the display controller. Check the MDP control island first.
 */
static bool mdp_powered(struct receiver *r)
{
	u32 mux;
	u32 isol = READ_ONCE(r->raw_isolation);
	u32 vc_mm = chopin_vcodec_mm_mask(r);
	u32 vc_mm2 = chopin_vcodec_mm2_mask(r);

	return domain_is(r, CAM_PARENTS | CAM_MAIN | CAM_RAW,
			 CAM_PARENTS | CAM_MAIN | READ_ONCE(r->owned_raw)) &&
	       (readl(r->spm + 0x34c) & 0x111f) == 0xd &&
	       !(readl(r->infra + 0x220) & (BIT(10) | BIT(23))) &&
	       ((readl(r->infra + 0x2d0) & ~vc_mm) & 0xf0fc03fc) == isol &&
	       ((readl(r->infra + 0xdc8) & ~vc_mm2) & 0xbd7) == READ_ONCE(r->image_isolation[0]) &&
	       !(readl(r->infra + 0xbb4) & BIT(20)) &&
	       !regmap_read(r->cam->top, 0x20, &mux) && (mux >> 8 & 0x8f) == 8 &&
	       sen_live(r);
}

/* The scanout path is live throughout. Borrow references only if all
 * four inherited clocks, the display bus and both islands are live.
 */
static bool display_bus_ready(struct cam_mdp *m)
{
	struct receiver *r = m->r;
	u32 mux, req, ack, aux, img1, img2, iso, vc_mm, vc_mm2;

	if (!m->display || !mdp_powered(r) || r->owned_raw != CAM_RAW)
		return false;
	vc_mm = chopin_vcodec_mm_mask(r);
	vc_mm2 = chopin_vcodec_mm2_mask(r);
	req = readl(r->infra + 0x2d0) & ~vc_mm;
	ack = readl(r->infra + 0x2ec) & ~vc_mm;
	aux = readl(r->infra + 0xdc8) & ~vc_mm2;
	img1 = readl(r->spm + 0x330);
	img2 = readl(r->spm + 0x334);
	iso = READ_ONCE(r->image_isolation[1]) | READ_ONCE(r->image_isolation[2]);
	return (readl(r->spm + 0x350) & 0x111f) == 0xd &&
	       !(readl(r->infra + 0x220) & BIT(6)) &&
	       (req & CHOPIN_DISP_MM_MASK) == iso &&
	       !chopin_disp_ipe_blocked(req, ack, aux, img1, img2) &&
	       !(readl(r->infra + 0xbb4) & BIT(21)) &&
	       (ack & CHOPIN_DISP_MM_MASK) != CHOPIN_DISP_MM_MASK &&
	       !regmap_read(r->cam->top, 0x20, &mux) && (mux & 0x8f) == 8 &&
	       !(readl(m->display + 0x110) & (BIT(19) | BIT(23) | BIT(27) | BIT(31)));
}

static int cam_ungate(struct cam_gate *g, bool shared)
{
	u32 val;
	int rc;

	if (!g->mask || !(readl(g->reg) & g->mask))
		return 0;
	writel(g->mask, g->reg + 8);
	rc = readl_poll_timeout(g->reg, val, !(val & g->mask), 5, 5000);
	if (rc) {
		writel(g->mask, g->reg + 4);
		return rc;
	}
	if (shared)
		WRITE_ONCE(g->voting, true);
	else
		WRITE_ONCE(g->owned, true);
	return 0;
}

static int cam_gate_prepare(struct clk_hw *hw)
{
	struct cam_gate *g = container_of(hw, struct cam_gate, hw);
	struct cam_mdp *m = g->mdp;

	/* CCF calls prepare only on the first reference. A camera-first
	 * prepare can also outlive the camera via M4U or a codec.
	 */
	if (g->index <= MDP_GALS && of_property_read_bool(of_root, "xiaomi,chopin-native-drm")) {
		guard(mutex)(&m->gate_lock);
		if ((readl(m->r->spm + 0x34c) & 0x111f) != 0xd ||
		    (READ_ONCE(m->allowed) && !mdp_powered(m->r)))
			return -EHOSTDOWN;
		return cam_ungate(g, true);
	}
	if (g->index >= DISP_INFRA && g->index <= DISP_MMU &&
	    of_property_read_bool(of_root, "xiaomi,chopin-native-drm")) {
		/* Native MTK DRM manages DIS MTCMOS & MMSYS SMI/IOMMU clocks directly. */
		WRITE_ONCE(g->voting, true);
		return 0;
	}
	if (!READ_ONCE(m->allowed) || !mdp_powered(m->r))
		return -EHOSTDOWN;
	if (g->index >= IMG1_APB) {
		u32 i = (g->index - IMG1_APB) / 2;
		u32 bit = BIT(12 + i);
		u32 cg_mask = i == 2 ? (BIT(1) | BIT(2)) : BIT(0);

		if (!(READ_ONCE(m->r->owned_img) & bit) || !domain_is(m->r, bit, bit) ||
		    !display_bus_ready(m) || READ_ONCE(m->r->image_isolation[i]) ||
		    (readl(m->image_cg[i]) & cg_mask))
			return -EHOSTDOWN;
		WRITE_ONCE(g->voting, true);
		return 0;
	}
	if (g->index >= DISP_INFRA) {
		if (!display_bus_ready(m))
			return -EHOSTDOWN;
		WRITE_ONCE(g->voting, true);
		return 0;
	}
	if (g->index >= RAW_A_APB && g->index < CAM14_APB) {
		/* The RAW island owns the three local clocks. Only accept
		 * the SMI reference while the powered gate reads enabled.
		 */
		u32 bit = g->index >= RAW_B_APB ? BIT(25) :
			  g->index >= RAW_C_APB ? BIT(26) : BIT(24);

		if (!(READ_ONCE(m->r->owned_raw) & bit) || !domain_is(m->r, bit, bit) ||
		    (readl(g->reg) & 7))
			return -EHOSTDOWN;
		WRITE_ONCE(g->voting, true);
		return 0;
	}
	if (g->index >= CAM14_APB && !display_bus_ready(m))
		return -EHOSTDOWN;
	return cam_ungate(g, false);
}

static void cam_gate_unprepare(struct clk_hw *hw)
{
	struct cam_gate *g = container_of(hw, struct cam_gate, hw);
	u32 val;

	if (g->index <= MDP_GALS && g->voting) {
		guard(mutex)(&g->mdp->gate_lock);
		if ((readl(g->mdp->r->spm + 0x34c) & 0x111f) == 0xd) {
			writel(g->mask, g->reg + 4);
			if (readl_poll_timeout(g->reg, val, val & g->mask, 5, 5000))
				WRITE_ONCE(g->mdp->gate_fault, true);
		}
		WRITE_ONCE(g->voting, false);
		return;
	}
	if (g->index >= RAW_A_APB && g->index != CAM14_SMI) {
		WRITE_ONCE(g->voting, false);
		return;
	}
	if (!g->owned || !mdp_powered(g->mdp->r))
		return;
	writel(g->mask, g->reg + 4);
	if (!readl_poll_timeout(g->reg, val, val & g->mask, 5, 5000))
		WRITE_ONCE(g->owned, false);
}

static unsigned long cam_gate_rate(struct clk_hw *hw, unsigned long parent)
{
	struct cam_gate *g = container_of(hw, struct cam_gate, hw);
	struct cam *cam = g->mdp->r->cam;

	if (g->index >= IMG1_APB)
		return mclk_parent_khz(cam) * 250UL;
	if (g->index >= DISP_INFRA) {
		u32 cfg = readl(cam->pll + 0x344);
		u32 div = FIELD_GET(GENMASK(26, 24), cfg);

		if (!(readl(cam->pll + 0x340) & 1) || div > 4)
			return 0;
		return ((cfg & GENMASK(21, 0)) * 26000000ULL) >> (16 + div);
	}
	if (g->index >= CAM_APB)
		return mclk_parent_khz(cam) * 250UL;
	return tvd_rate_khz(cam) * 1000UL;
}

static const struct clk_ops cam_gate_ops = {
	.prepare = cam_gate_prepare, .unprepare = cam_gate_unprepare,
	.recalc_rate = cam_gate_rate,
};

static int mdp_setup(struct receiver *r)
{
	static const u32 masks[K10A_CAMERA_CLOCKS] = {
		[MDP_APB] = BIT(31), [MDP_SMI1] = BIT(8), [MDP_SMI2] = BIT(12),
		[MDP_GALS] = BIT(1), [CAM_LARB13] = BIT(0), [CAM14_SMI] = BIT(2)
	};
	static const char *const names[] = { "chopin_mdp_apb", "chopin_mdp_smi1",
		"chopin_mdp_smi2", "chopin_mdp_gals", "chopin_cam_apb", "chopin_cam_larb13",
		"chopin_cam_rawa_apb", "chopin_cam_rawa_smi", "chopin_cam_rawc_apb", "chopin_cam_rawc_smi",
		"chopin_cam_rawb_apb", "chopin_cam_rawb_smi", "chopin_cam_14_apb", "chopin_cam_14_smi",
		"chopin_cam_disp_infra", "chopin_cam_disp_smi", "chopin_cam_disp_gals", "chopin_cam_disp_mmu",
		"chopin_cam_img1_apb", "chopin_cam_img1_smi", "chopin_cam_img2_apb", "chopin_cam_img2_smi",
		"chopin_cam_ipe_apb", "chopin_cam_ipe_smi" };
	struct device *dev = r->cam->dev;
	struct clk_hw_onecell_data *provider;
	struct cam_mdp *m;
	int i, rc;

	if (!of_property_read_bool(dev->of_node, "xiaomi,k10a-camera-mdp"))
		return 0;
	BUILD_BUG_ON(ARRAY_SIZE(names) != K10A_CAMERA_CLOCKS);
	BUILD_BUG_ON(ARRAY_SIZE(masks) != K10A_CAMERA_CLOCKS);
	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	provider = devm_kzalloc(dev, struct_size(provider, hws, K10A_CAMERA_CLOCKS), GFP_KERNEL);
	if (!m || !provider)
		return -ENOMEM;
	m->r = r;
	mutex_init(&m->gate_lock);
	m->mdp = devm_ioremap(dev, 0x1f000000, 0x1000);
	m->common = devm_ioremap(dev, 0x1f002000, 0x1000);
	m->iommu = devm_ioremap(dev, 0x1f027000, 0x1000);
	m->larb = devm_ioremap(dev, 0x1a001000, 0x1000);
	m->display = devm_ioremap(dev, 0x14116000, 0x1000);
	if (!m->mdp || !m->common || !m->iommu || !m->larb || !m->display)
		return -ENOMEM;
	m->image_cg[0] = devm_ioremap(dev, 0x15020000, 0x1000);
	m->image_cg[1] = devm_ioremap(dev, 0x15820000, 0x1000);
	m->image_cg[2] = devm_ioremap(dev, 0x1b000000, 0x1000);
	if (!m->image_cg[0] || !m->image_cg[1] || !m->image_cg[2])
		return -ENOMEM;
	provider->num = K10A_CAMERA_CLOCKS;
	for (i = 0; i < K10A_CAMERA_CLOCKS; i++) {
		struct cam_gate *g = &m->gates[i];
		struct clk_init_data init = {
			.name = names[i], .ops = &cam_gate_ops,
			.flags = CLK_IGNORE_UNUSED | CLK_GET_RATE_NOCACHE,
		};

		g->mdp = m;
		g->index = i;
		g->mask = masks[i];
		g->hw.init = &init;
		g->reg = i >= CAM_APB ? r->cg : m->mdp + (i == MDP_APB ? 0x100 : 0x110);
		if (i >= RAW_A_APB && i < CAM14_APB) {
			g->reg = devm_ioremap(dev, i >= RAW_B_APB ? 0x1a06f000 :
					      i >= RAW_C_APB ? 0x1a08f000 : 0x1a04f000, 0x1000);
			if (!g->reg)
				return -ENOMEM;
		}
		rc = devm_clk_hw_register(dev, &g->hw);
		if (rc)
			return rc;
		g->clk = devm_clk_hw_get_clk(dev, &g->hw, names[i]);
		if (IS_ERR(g->clk))
			return PTR_ERR(g->clk);
		provider->hws[i] = &g->hw;
	}
	r->mdp = m;
	return devm_of_clk_add_hw_provider(dev, of_clk_hw_onecell_get, provider);
}

static void mdp_snapshot(struct cam_mdp *m, u32 *out)
{
	out[0] = readl(m->mdp + 0x100);
	out[1] = readl(m->mdp + 0x110);
	out[2] = readl(m->r->cg);
}

/* Compare the underlying handoff state even if a shared CCF reference
 * arrived or disappeared during the camera session. Only votes that
 * actually cleared a gate change its expected idle bit.
 */
static bool mdp_idle_snapshot(struct cam_mdp *m, u32 *out)
{
	int i;

	guard(mutex)(&m->gate_lock);
	if (m->gate_fault)
		return false;
	mdp_snapshot(m, out);
	for (i = MDP_APB; i <= MDP_GALS; i++) {
		struct cam_gate *g = &m->gates[i];
		u32 *word = &out[i == MDP_APB ? 0 : 1];

		if (g->voting) {
			if (*word & g->mask)
				return false;
			*word |= g->mask;
		}
	}
	return true;
}

static int mdp_quiesce(struct cam_mdp *m)
{
	struct receiver *r = m->r;
	u32 state[3];
	int i, rc;

	if (!m->allowed)
		return 0;
	while (m->enabled)
		clk_disable_unprepare(m->gates[--m->enabled].clk);
	WRITE_ONCE(m->allowed, false);
	for (i = 0; i < K10A_GATE_COUNT; i++) {
		int retry;

		/* Supplier runtime suspend can be queued by the DMA endpoint. */
		for (retry = 0; retry < 120 && READ_ONCE(m->gates[i].owned); ++retry)
			usleep_range(1000, 1400);
		if (READ_ONCE(m->gates[i].owned))
			goto fault;
	}
	if (!mdp_powered(r) || !mdp_idle_snapshot(m, state))
		goto fault;
	if (((state[0] ^ m->before[0]) & BIT(31)) ||
	    ((state[1] ^ m->before[1]) & 0x1102) ||
	    ((state[2] ^ m->before[2]) & (BIT(0) | BIT(2))))
		goto fault;
	rc = receiver_vote(r, false);
	return rc;
fault:
	r->cam->fault = true;
	return -EIO;
}

static int mdp_wake(struct cam_mdp *m)
{
	struct receiver *r = m->r;
	int i, rc;

	lockdep_assert_held(&r->cam->lock);
	if (!r->proven || r->domain_owned || r->cam->fault || m->allowed)
		return -EBUSY;
	m->stage = 1;
	rc = receiver_vote(r, true);
	if (rc)
		return rc;
	m->stage = 2;
	m->protection[0] = readl(r->infra + 0x220);
	m->protection[1] = readl(r->infra + 0x2d0);
	m->protection[2] = readl(r->infra + 0xdc8);
	m->protection[3] = readl(r->infra + 0xbb4);
	m->tvd_khz = tvd_rate_khz(r->cam);
	if (!mdp_powered(r) || !m->tvd_khz)
		return receiver_vote(r, false) ?: -EHOSTDOWN;
	if (!mdp_idle_snapshot(m, m->before))
		return receiver_vote(r, false) ?: -EIO;
	WRITE_ONCE(m->allowed, true);
	for (i = 0; i < K10A_GATE_COUNT; ++i) {
		m->stage = 3 + i;
		rc = clk_prepare_enable(m->gates[i].clk);
		if (rc)
			return mdp_quiesce(m) ?: rc;
		m->enabled++;
	}
	m->stage = 9;
	mdp_snapshot(m, m->after);
	if ((m->after[0] & BIT(31)) || (m->after[1] & 0x1102) ||
	    (m->after[2] & BIT(0)) || !mdp_powered(r))
		return mdp_quiesce(m) ?: -EIO;
	/* These are reads only. The ACK drivers own all programming of
	 * SMI routes, address translations and interrupts.
	 */
	m->stage = 10;
	m->bus = readl(m->common + 0x220);
	m->preexisting = !!readl(m->iommu);
	m->ctl = readl(m->iommu + 0x110);
	m->irq = readl(m->iommu + 0x124);
	m->port = readl(m->larb + 0x380);
	return 0;
}

#include "chopin-cam-dma.h"

static ssize_t memory_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cam *cam = dev_get_drvdata(dev);
	struct cam_mdp *m = cam->receiver->mdp;
	int n;

	if (!m)
		return -ENODEV;
	guard(mutex)(&cam->lock);
	n = sysfs_emit(buf, "inspected=%u bound=%u verified=%u live=%u refs=%u stage=%u result=%d\n",
		       m->inspected, m->bound, m->test_ok, m->allowed, m->enabled, m->stage, m->last);
	n += sysfs_emit_at(buf, n, "tvd_khz=%u protection=%x,%x,%x,%x before=%x,%x,%x after=%x,%x,%x\n",
			   m->tvd_khz, m->protection[0], m->protection[1], m->protection[2],
			   m->protection[3], m->before[0], m->before[1], m->before[2],
			   m->after[0], m->after[1], m->after[2]);
	n += sysfs_emit_at(buf, n, "bus=%x table_present=%u control=%x irq=%x larb=%x tests=%u maps=%u pages=%u\n",
				 m->bus, m->preexisting, m->ctl, m->irq, m->port,
				 m->tests, m->maps, m->pages);
	return n + sysfs_emit_at(buf, n, "probes=%u probe_result=%d geometry=%u pm=%u\n",
				 m->probes, m->probe_result, m->geometry, m->pm_on);
}

static ssize_t memory_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	struct cam *cam = dev_get_drvdata(dev);
	struct receiver *r = cam->receiver;
	struct cam_mdp *m = r->mdp;
	int rc;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!m)
		return -ENODEV;
	guard(mutex)(&cam->lock);
	if (r->armed || r->held || r->sen_users || r->kd_users || r->cal_users || cam->fault)
		return -EBUSY;
	if (sysfs_streq(buf, "inspect") && !m->inspected) {
		rc = mdp_wake(m);
		if (!rc) {
			rc = mdp_quiesce(m);
			if (!rc)
				m->inspected = true;
		}
	} else if (sysfs_streq(buf, "test") && m->inspected && !m->test_ok) {
		rc = mdp_wake(m);
		if (!rc) {
			rc = mdp_endpoint_start(m);
			if (!rc)
				rc = mdp_selftest(m);
			rc = mdp_endpoint_stop(m) ?: rc;
			rc = mdp_quiesce(m) ?: rc;
			if (!rc)
				m->test_ok = true;
		}
	} else {
		return -EINVAL;
	}
	m->last = rc;
	return rc ? rc : count;
}
static struct device_attribute dev_attr_memory = __ATTR(memory, 0600, memory_show, memory_store);
#endif
