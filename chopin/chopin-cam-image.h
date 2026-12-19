/* SPDX-License-Identifier: GPL-2.0-only */
/* Paired MT6893 image post-processing paths. The display remains in
 * its physical LK configuration. No DIP submissions are made here.
 */
#ifndef CHOPIN_CAM_IMAGE_H
#define CHOPIN_CAM_IMAGE_H
#define IMAGE_DOMAINS (BIT(12) | BIT(13) | BIT(14))
#define IMAGE_GATES (BIT(0) | BIT(2))
#define IMAGE1_GATES (BIT(0) | BIT(2) | BIT(6) | BIT(8))
#define IPE_GATES (BIT(1) | BIT(2) | BIT(5))

struct image_bus {
	struct receiver *r;
	struct isp_island unit[3];
	void __iomem *larb[3];
	struct platform_device *output[2];
	void __iomem *output_larb[2];
	u32 output_port, output_count, output_ports;
	u32 output_on;
	u32 stage, cycles, ports, active, last_clock[3], start[3];
	bool verified;
	int last;
};

static inline u32 image_gate_mask(int index)
{
	if (index == 2)
		return IPE_GATES;
	return index == 0 ? IMAGE1_GATES : IMAGE_GATES;
}

static inline u32 image_close_gate(int index)
{
	if (index == 2)
		return BIT(5);
	return index == 0 ? (BIT(2) | BIT(6) | BIT(8)) : BIT(2);
}

static inline u32 image_busy_reg(const struct isp_island *p, int index)
{
	return index == 2 ? (readl(p->core + 0x04) & 1U) : readl(p->core + 0x1000);
}

static int image_protect(struct image_bus *b, int index, u32 bit, bool isolate)
{
	struct receiver *r = b->r;
	struct isp_island *p = &b->unit[index];
	/* MM2 is distinct from MM. IMG2 and IPE share MM with DIS. */
	void __iomem *base = r->infra + (index ? 0x2d0 : 0xdc8);
	void __iomem *ack = r->infra + (index ? 0x2ec : 0xdd8);
	u32 val;
	int rc;

	if (index >= 1 && isolate && (r->image_isolation[0] != 0x300 ||
				      (readl(r->spm + 0x330) & 0x111f) != 0x1112))
		return -EHOSTDOWN;
	if (index == 2 && isolate && (r->image_isolation[1] != 0xc000 ||
				      (readl(r->spm + 0x334) & 0x111f) != 0x1112))
		return -EHOSTDOWN;
	if (index == 1 && !isolate && r->image_isolation[2])
		return -EHOSTDOWN;
	if (index == 0 && !isolate && (r->image_isolation[1] || r->image_isolation[2]))
		return -EHOSTDOWN;
	writel(bit, base + (isolate ? 4 : 8));
	if (isolate)
		rc = readl_poll_timeout(ack, val, val & bit, 10, 20000);
	else
		rc = readl_poll_timeout(base, val, !(val & bit), 10, 20000);
	r->image_isolation[index] = readl(base) & (p->first | p->second);
	if (!!(r->image_isolation[index] & bit) != isolate)
		return rc ?: -EIO;
	return rc;
}

static int image_on(struct image_bus *b, int index)
{
	struct receiver *r = b->r;
	struct isp_island *p = b->unit + index;
	u32 val;
	int rc;

	b->stage = 10 + index * 10;
	if ((readl(p->pwr) & 0x111f) != 0x1112 ||
	    !domain_is(r, IMAGE_DOMAINS, r->owned_img) || !display_bus_ready(r->mdp))
		return -EBUSY;
	raw_update(p, 0, BIT(2));
	raw_update(p, 0, BIT(3));
	rc = readl_poll_timeout(r->spm + 0x16c, val,
				(val & p->bit) && domain_is(r, p->bit, p->bit), 10, 20000);
	if (rc) {
		raw_update(p, BIT(2) | BIT(3), 0);
		if (!domain_is(r, p->bit, 0))
			r->cam->fault = true;
		return rc;
	}
	r->owned_img |= p->bit;
	b->stage++;
	raw_update(p, BIT(4), 0);
	raw_update(p, BIT(1), 0);
	raw_update(p, 0, BIT(0));
	raw_update(p, CAM_SRAM, 0);
	rc = readl_poll_timeout(p->pwr, val, !(val & CAM_SRAM_ACK), 10, 20000);
	if (rc || (val & 0x111f) != 0xd)
		return rc ?: -EIO;
	b->stage++;
	rc = image_protect(b, index, p->second, false);
	if (!rc)
		rc = image_protect(b, index, p->first, false);
	if (rc)
		return rc;
	if (!domain_is(r, IMAGE_DOMAINS, r->owned_img) || !display_bus_ready(r->mdp))
		return -EIO;
	b->stage++;
	b->last_clock[index] = readl(p->cg);
	p->ungated = b->last_clock[index] & image_gate_mask(index);
	rc = raw_clk(p->cg, p->ungated, true);
	if (rc)
		return rc;
	b->stage++;
	b->start[index] = image_busy_reg(p, index);
	if (b->start[index])
		return -EBUSY;
	b->active |= BIT(index);
	return 0;
}

static int image_off(struct image_bus *b, int index)
{
	struct receiver *r = b->r;
	struct isp_island *p = b->unit + index;
	u32 val;
	int rc;

	if (!(r->owned_img & p->bit))
		return 0;
	b->stage = 60 + index * 10;
	if (!domain_is(r, p->bit, p->bit))
		return -EHOSTDOWN;
	if ((b->active & BIT(index)) && image_busy_reg(p, index))
		return -EBUSY;
	/* The board's LARB9/11/20 and IPE subcom gates have a no-op disable.
	 * Keep the SMI clocks through both protection acknowledgements; they
	 * reset with the power domain. Restore only the DIP or RSC clock.
	 */
	rc = raw_clk(p->cg, p->ungated & image_close_gate(index), false);
	if (rc)
		return rc;
	p->ungated = 0;
	b->active &= ~BIT(index);
	b->stage++;
	rc = image_protect(b, index, p->first, true);
	if (!rc)
		rc = image_protect(b, index, p->second, true);
	if (rc)
		return rc;
	b->stage++;
	raw_update(p, 0, CAM_SRAM);
	rc = readl_poll_timeout(p->pwr, val, val & CAM_SRAM_ACK, 10, 20000);
	if (rc)
		return rc;
	raw_update(p, 0, BIT(1));
	raw_update(p, 0, BIT(4));
	raw_update(p, BIT(0), 0);
	raw_update(p, BIT(2), 0);
	raw_update(p, BIT(3), 0);
	b->stage++;
	rc = readl_poll_timeout(r->spm + 0x16c, val,
				!(val & p->bit) && domain_is(r, p->bit, 0), 10, 20000);
	if (rc || (readl(p->pwr) & 0x111f) != 0x1112)
		return rc ?: -EIO;
	r->owned_img &= ~p->bit;
	return 0;
}

static int image_pair_down(struct image_bus *b)
{
	int i, rc;

	for (i = 0; i < 3; i++) {
		if ((b->active & BIT(i)) && image_busy_reg(b->unit + i, i)) {
			b->stage = 60 + i * 10;
			b->r->cam->fault = true;
			return -EBUSY;
		}
	}
	/* Isolate IMG1 (MM2), then IMG2 (MM 14/15), then IPE (MM 16/17). */
	rc = image_off(b, 0);
	if (!rc)
		rc = image_off(b, 1);
	if (!rc)
		rc = image_off(b, 2);
	if (rc)
		b->r->cam->fault = true;
	return rc;
}

static int image_pair_up(struct image_bus *b)
{
	struct receiver *r = b->r;
	bool cold = !r->image_isolation[1] && !r->image_isolation[2];
	u32 mux, ipe_mux;
	int rc;

	b->stage = 1;
	if (r->owned_img || b->active || r->mdp->post_refs ||
	    r->raw->endpoints != 15 || raw_display_check(r->raw, true) ||
	    regmap_read(r->cam->top, 0x20, &mux) || (mux & 0x8f8f0000) != 0x01010000 ||
	    regmap_read(r->cam->top, 0x30, &ipe_mux) || (ipe_mux & 0x80) || (ipe_mux & 0x0f) > 8 ||
	    mclk_parent_khz(r->cam) != 2496000 ||
	    !domain_is(r, IMAGE_DOMAINS, 0) ||
	    (readl(r->spm + 0x330) & 0x111f) != 0x1112 ||
	    (readl(r->spm + 0x334) & 0x111f) != 0x1112 ||
	    (readl(r->spm + 0x338) & 0x111f) != 0x1112)
		return -EHOSTDOWN;
	/* On first use all MM/MM2 bits are clear. On warm entry release IPE
	 * first, then IMG2, then IMG1 so overlapping DIS signatures hold.
	 */
	rc = image_on(b, cold ? 0 : 2);
	if (!rc)
		rc = image_on(b, 1);
	if (!rc)
		rc = image_on(b, cold ? 2 : 0);
	if (rc && !r->cam->fault) {
		u32 failed = b->stage;

		if (!image_pair_down(b))
			b->stage = failed;
	}
	return rc;
}

static int image_attach(struct image_bus *b, int i, bool test)
{
	static const char *const children[] = { "dip-a-dma", "dip-b-dma", "ipe-rsc-dma" };
	struct receiver *r = b->r;
	struct cam_mdp *m = r->mdp;
	struct device *parent = r->cam->dev;
	struct platform_device *pdev = m->post[i];
	struct device_node *node;
	int port, first_port = i == 2 ? 4 : 0, end_port = i == 2 ? 6 : 15;
	int rc;

	b->stage = 35 + i * 3;
	if (!pdev) {
		node = of_get_child_by_name(parent->of_node, children[i]);
		if (!node)
			return -ENODEV;
		pdev = of_platform_device_create(node, NULL, parent);
		of_node_put(node);
		if (!pdev)
			return -ENODEV;
		rc = devm_add_action_or_reset(parent, raw_drop_endpoint, pdev);
		if (rc)
			return rc;
		m->post[i] = pdev;
	}
	b->stage++;
	if (platform_get_drvdata(pdev) != m || !mdp_domain(&pdev->dev) ||
	    mdp_domain(&pdev->dev) != mdp_domain(&m->endpoint->dev))
		return -EXDEV;
	rc = pm_runtime_resume_and_get(&pdev->dev);
	if (rc < 0)
		return rc;
	m->post_refs |= BIT(i);
	b->stage++;
	if (!READ_ONCE(m->gates[IMG1_LARB + i * 2].voting))
		return -EHOSTDOWN;
	for (port = first_port; port < end_port; port++) {
		if ((readl(b->larb[i] + 0x380 + 4 * port) & 0xff01) != 0xaa01)
			return -EIO;
		b->ports++;
	}
	if (i == 0) {
		for (port = 18; port <= 25; port++) {
			if ((readl(b->larb[0] + 0x380 + 4 * port) & 0xff01) != 0xaa01)
				return -EIO;
			b->ports++;
		}
	}
	return test ? mdp_test_for(m, &pdev->dev) : 0;
}

/* MDP even (LARB2: RDMA0/2, WROT0/2) and odd (LARB3: RDMA1/3, WROT1/3)
 * share the M4U1 camera domain. Check all 8 ports before any transfer.
 */
static int image_output_get(struct image_bus *b, bool probe)
{
	static const char *const names[2] = { "mdp-even-dma", "mdp-odd-dma" };
	struct cam_mdp *m = b->r->mdp;
	struct device *parent = b->r->cam->dev;
	struct device_node *node;
	int lane, port, rc;

	b->stage = 45;
	if (b->output_on || m->post_refs != 7 || raw_display_check(b->r->raw, true))
		return -EBUSY;
	b->output_ports = 0;
	for (lane = 0; lane < 2; lane++) {
		struct platform_device *pdev = b->output[lane];

		b->stage = 45;
		if (!pdev) {
			node = of_get_child_by_name(parent->of_node, names[lane]);
			if (!node)
				return -ENODEV;
			pdev = of_platform_device_create(node, NULL, parent);
			of_node_put(node);
			if (!pdev)
				return -ENODEV;
			rc = devm_add_action_or_reset(parent, raw_drop_endpoint, pdev);
			if (rc)
				return rc;
			b->output[lane] = pdev;
		}
		b->stage++;
		if (platform_get_drvdata(pdev) != m || !mdp_domain(&pdev->dev) ||
		    mdp_domain(&pdev->dev) != mdp_domain(&m->endpoint->dev))
			return -EXDEV;
		b->stage++;
		rc = pm_runtime_resume_and_get(&pdev->dev);
		if (rc < 0)
			return rc;
		b->output_on |= BIT(lane);
		b->stage++;
		if (!mdp_powered(b->r) || (readl(m->mdp + 0x100) & BIT(31)) ||
		    (readl(m->mdp + 0x110) & (BIT(1) | BIT(8) | BIT(12))))
			return -EHOSTDOWN;
		for (port = 0; port < 4; port++) {
			u32 val = readl(b->output_larb[lane] + 0x380 + 4 * port) & 0xff01;

			if (!lane && port == 2)
				b->output_port = val;
			if (val != 0xaa01)
				return -EIO;
			b->output_ports++;
		}
		b->stage++;
		if (probe) {
			rc = mdp_test_for(m, &pdev->dev);
			if (rc)
				return rc;
		}
	}
	if (probe)
		b->output_count++;
	return 0;
}

static int image_stop(struct image_bus *b)
{
	struct cam_mdp *m = b->r->mdp;
	int i, rc = 0;

	for (i = 1; i >= 0; i--) {
		if (b->output_on & BIT(i)) {
			int ret = pm_runtime_put_sync_suspend(&b->output[i]->dev);

			b->output_on &= ~BIT(i);
			if (ret < 0) {
				b->r->cam->fault = true;
				return ret;
			}
		}
	}
	for (i = 2; i >= 0; i--) {
		if (m->post_refs & BIT(i)) {
			int ret = pm_runtime_put_sync_suspend(&m->post[i]->dev);

			m->post_refs &= ~BIT(i);
			if (ret < 0)
				rc = ret;
		}
	}
	for (i = IMG1_APB; i < K10A_CAMERA_CLOCKS; i++) {
		int retry;

		for (retry = 0; retry < 150 && READ_ONCE(m->gates[i].voting); ++retry)
			usleep_range(1000, 1500);
		if (READ_ONCE(m->gates[i].voting))
			rc = -EBUSY;
	}
	if (rc) {
		b->r->cam->fault = true;
		return rc;
	}
	rc = image_pair_down(b);
	if (!rc)
		rc = raw_display_check(b->r->raw, true);
	if (!rc) {
		b->stage = 0;
		b->cycles++;
	}
	return rc;
}

static int image_start(struct image_bus *b, bool probe)
{
	int rc;

	if (!b || (!probe && !b->verified))
		return -EHOSTDOWN;
	rc = image_pair_up(b);
	if (rc)
		return rc;
	b->ports = 0;
	rc = image_attach(b, 0, probe);
	if (!rc)
		rc = image_attach(b, 1, probe);
	if (!rc)
		rc = image_attach(b, 2, probe);
	if (!rc)
		rc = image_output_get(b, probe);
	if (!rc)
		rc = raw_display_check(b->r->raw, true);
	if (rc) {
		u32 failed = b->stage;

		if (!image_stop(b))
			b->stage = failed;
	} else {
		b->stage = 50;
	}
	return rc;
}

static int image_trial(struct receiver *r)
{
	struct image_bus *b = r->images;
	int rc, n;

	if (!b || !r->raw->routes_ok || r->armed || r->held || b->verified || r->cam->fault ||
	    READ_ONCE(r->heap->map_count) || (!r->heap->online && atomic_read(&r->heap->clients)))
		return -EBUSY;
	rc = raw_session_start(r->raw, false);
	if (rc)
		return rc;
	for (n = 0; !rc && n < 2; ++n) {
		rc = image_start(b, true);
		if (!rc)
			rc = image_stop(b);
	}
	if (!r->cam->fault && !r->owned_img)
		rc = raw_session_stop(r->raw) ?: rc;
	b->last = rc;
	b->verified = !rc;
	return rc;
}

static int image_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct image_bus *b;
	int i;

	b = devm_kzalloc(dev, sizeof(*b), GFP_KERNEL);
	if (!b)
		return -ENOMEM;
	r->images = b;
	b->r = r;
	b->output_larb[0] = devm_ioremap(dev, 0x1f003000, 0x1000);
	b->output_larb[1] = devm_ioremap(dev, 0x1f004000, 0x1000);
	if (!b->output_larb[0] || !b->output_larb[1])
		return -ENOMEM;
	for (i = 0; i < 3; i++) {
		static const u32 bases[3] = { 0x15020000, 0x15820000, 0x1b000000 };
		static const u32 firsts[3] = { BIT(8), BIT(14), BIT(16) };
		struct isp_island *p = b->unit + i;
		u32 base = bases[i];

		p->pwr = r->spm + 0x330 + 4 * i;
		p->bit = BIT(12 + i);
		p->first = firsts[i];
		p->second = p->first << 1;
		p->cg = r->mdp->image_cg[i];
		p->core = devm_ioremap(dev, base + (i == 2 ? 0x3000 : 0x1000),
				       i == 2 ? 0x1000 : 0x2000);
		b->larb[i] = devm_ioremap(dev, base + (i == 2 ? 0xf000 : 0xe000), 0x1000);
		if (!p->core || !b->larb[i])
			return -ENOMEM;
	}
	return 0;
}

static int image_stats(struct receiver *r, char *buf, int n)
{
	struct image_bus *b = r->images;

	if (!b)
		return 0;
	return sysfs_emit_at(buf, n, "dip_verified=%u stage=%u result=%d cycles=%u active=%u ports=%u refs=%u owned=%x isolate=%x,%x,%x clock=%x,%x,%x start=%x,%x,%x\n"
			     "wrot_path=%u on=%u port=%x tests=%u ports=%u\n",
			     b->verified, b->stage, b->last, b->cycles, b->active, b->ports,
			     r->mdp->post_refs, r->owned_img, r->image_isolation[0],
			     r->image_isolation[1], r->image_isolation[2], b->last_clock[0],
			     b->last_clock[1], b->last_clock[2], b->start[0], b->start[1],
			     b->start[2], !!b->output[0] + !!b->output[1], b->output_on,
			     b->output_port, b->output_count, b->output_ports);
}
#endif
