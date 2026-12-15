/* SPDX-License-Identifier: GPL-2.0-only */
/* K10A ISP6s. Require independent M4U verification before testing
 * the three camera islands. No data transfer or streaming here.
 */
#ifndef CHOPIN_CAM_RAW_H
#define CHOPIN_CAM_RAW_H

#define RAW_MAIN_GATE	(BIT(6) | BIT(7))
#define RAW_CG_MASK	GENMASK(2, 0)
#define RAW_ISOLATE	GENMASK(23, 18)

struct isp_island {
	void __iomem *pwr, *cg, *core;
	u32 bit, first, second, ungated, initial, clock, en, dma[2], vf, sen, idle;
};

struct cam_raw {
	struct receiver *r;
	struct isp_island pipe[3];
	u32 main_gate, stage, runs, mask;
	int last;
	bool qualified;
};

static void raw_update(struct isp_island *p, u32 clear, u32 set)
{
	writel((readl(p->pwr) & ~clear) | set, p->pwr);
	readl(p->pwr);
}

static int raw_clk(void __iomem *reg, u32 mask, bool enable)
{
	u32 val;

	if (!mask)
		return 0;
	writel(mask, reg + (enable ? 8 : 4));
	return readl_poll_timeout(reg, val, (val & mask) == (enable ? 0 : mask), 5, 5000);
}

static int raw_bus(struct receiver *r, u32 mask, bool isolate)
{
	u32 val;
	int rc;

	writel(mask, r->infra + (isolate ? 0x2d4 : 0x2d8));
	if (isolate)
		rc = readl_poll_timeout(r->infra + 0x2ec, val, (val & mask) == mask, 10, 20000);
	else
		rc = readl_poll_timeout(r->infra + 0x2d0, val, !(val & mask), 10, 20000);
	r->raw_isolation = readl(r->infra + 0x2d0) & RAW_ISOLATE;
	if (!!(r->raw_isolation & mask) != isolate)
		return rc ?: -EIO;
	return rc;
}

static int raw_power_up(struct cam_raw *s, int i)
{
	struct receiver *r = s->r;
	struct isp_island *p = &s->pipe[i];
	u32 v;
	int rc;

	s->stage = 10 + i * 10;
	if (!domain_is(r, CAM_PARENTS | CAM_MAIN | CAM_RAW,
		       CAM_PARENTS | CAM_MAIN | r->owned_raw) ||
	    !sen_live(r) || (readl(p->pwr) & 0x111f) != 0x1112)
		return -EBUSY;
	raw_update(p, 0, BIT(2));
	raw_update(p, 0, BIT(3));
	rc = readl_poll_timeout(r->spm + 0x16c, v,
				(v & p->bit) && domain_is(r, p->bit, p->bit), 10, 20000);
	if (rc) {
		raw_update(p, BIT(2) | BIT(3), 0);
		if (!domain_is(r, p->bit, 0))
			r->cam->fault = true;
		return rc;
	}
	r->owned_raw |= p->bit;
	s->stage++;
	raw_update(p, BIT(4), 0);
	raw_update(p, BIT(1), 0);
	raw_update(p, 0, BIT(0));
	raw_update(p, CAM_SRAM, 0);
	rc = readl_poll_timeout(p->pwr, v, !(v & CAM_SRAM_ACK), 10, 20000);
	if (rc || (v & 0x111f) != 0xd)
		return rc ?: -EIO;
	s->stage++;
	rc = raw_bus(r, p->second, false);
	if (!rc)
		rc = raw_bus(r, p->first, false);
	if (rc)
		return rc;
	if (!domain_is(r, p->bit | CAM_MAIN, p->bit | CAM_MAIN))
		return -EIO;
	s->stage++;
	p->clock = readl(p->cg);
	p->ungated = p->clock & RAW_CG_MASK;
	rc = raw_clk(p->cg, p->ungated, true);
	if (rc)
		return rc;
	s->stage++;
	/* Both the B driver and the ISP6s v1 kernel API use these offsets.
	 * Read enable bits only. No DMA addresses, sensor or image data.
	 */
	p->en = readl(p->core + 0x4);
	p->dma[0] = readl(p->core + 0x14);
	p->dma[1] = readl(p->core + 0x18);
	p->idle = readl(p->core + 0x78);
	p->sen = readl(p->core + 0x1f00);
	p->vf = readl(p->core + 0x1f04);
	s->mask |= BIT(i);
	if ((p->sen | p->vf) & BIT(0) || p->dma[0] || p->dma[1])
		return -EBUSY;
	return 0;
}

static int raw_power_down(struct cam_raw *s, int i)
{
	struct receiver *r = s->r;
	struct isp_island *p = &s->pipe[i];
	u32 val;
	int rc;

	if (!(r->owned_raw & p->bit))
		return 0;
	if (!domain_is(r, p->bit | CAM_MAIN, p->bit | CAM_MAIN))
		return -EIO;
	s->stage = 50 + 10 * i;
	rc = raw_clk(p->cg, p->ungated, false);
	if (rc)
		return rc;
	p->ungated = 0;
	s->stage++;
	rc = raw_bus(r, p->first, true);
	if (!rc)
		rc = raw_bus(r, p->second, true);
	if (rc)
		return rc;
	s->stage++;
	raw_update(p, 0, CAM_SRAM);
	rc = readl_poll_timeout(p->pwr, val, val & CAM_SRAM_ACK, 10, 20000);
	if (rc)
		return rc;
	raw_update(p, 0, BIT(1));
	raw_update(p, 0, BIT(4));
	raw_update(p, BIT(0), 0);
	raw_update(p, BIT(2), 0);
	raw_update(p, BIT(3), 0);
	s->stage++;
	rc = readl_poll_timeout(r->spm + 0x16c, val,
				!(val & p->bit) && domain_is(r, p->bit, 0), 10, 20000);
	if (rc || (readl(p->pwr) & 0x111f) != 0x1112)
		return rc ?: -EIO;
	r->owned_raw &= ~p->bit;
	return 0;
}

static int raw_down(struct cam_raw *s)
{
	struct receiver *r = s->r;
	int i, rc;

	for (i = 0; i < ARRAY_SIZE(s->pipe); i++) {
		rc = raw_power_down(s, i);
		if (rc)
			goto fault;
	}
	rc = raw_clk(r->cg, s->main_gate, false);
	if (rc)
		goto fault;
	s->main_gate = 0;
	return 0;
fault:
	r->cam->fault = true;
	return rc;
}

static int raw_up(struct cam_raw *s)
{
	struct receiver *r = s->r;
	bool cold = r->raw_isolation == 0;
	int i, j, rc;

	s->mask = 0;
	s->stage = 2;
	if (!r->mdp->test_ok || !r->mdp->pm_on || r->owned_raw || !mdp_powered(r) ||
	    (!cold && r->raw_isolation != RAW_ISOLATE))
		return -EBUSY;
	for (i = 0; i < ARRAY_SIZE(s->pipe); i++) {
		s->pipe[i].initial = readl(s->pipe[i].pwr);
		if ((s->pipe[i].initial & 0x111f) != 0x1112)
			return -EBUSY;
	}
	s->main_gate = readl(r->cg) & RAW_MAIN_GATE;
	rc = raw_clk(r->cg, s->main_gate, true);
	/* The first boot can hand over inactive domains with no request
	 * asserted. Start A first then, to keep A available for rollback.
	 */
	for (i = 0; !rc && i < ARRAY_SIZE(s->pipe); ++i) {
		j = cold ? i : 2 - i;
		rc = raw_power_up(s, j);
	}
	if (!rc && (r->owned_raw != CAM_RAW || r->raw_isolation || !mdp_powered(r)))
		rc = -EIO;
	if (rc) {
		u32 failed = s->stage;

		if (!raw_down(s))
			s->stage = failed;
	}
	return rc;
}

static int raw_trial(struct cam_raw *s)
{
	struct receiver *r = s->r;
	struct cam_mdp *m = r->mdp;
	int rc;

	s->stage = 1;
	rc = mdp_wake(m);
	if (rc)
		return rc;
	rc = mdp_endpoint_start(m);
	if (!rc)
		rc = raw_up(s);
	if (!rc)
		rc = raw_down(s);
	if (!r->cam->fault && !r->owned_raw) {
		rc = mdp_endpoint_stop(m) ?: rc;
		rc = mdp_quiesce(m) ?: rc;
	}
	if (!rc && (r->raw_isolation != RAW_ISOLATE || !domain_is(r, CAM_RAW | CAM_MAIN, 0)))
		rc = -EIO;
	if (!rc) {
		s->stage = 0;
		s->runs++;
	}
	return rc;
}

static int raw_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct cam_raw *s;
	int i;

	if (!r->mdp)
		return 0;
	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->r = r;
	for (i = 0; i < ARRAY_SIZE(s->pipe); i++) {
		struct isp_island *p = &s->pipe[i];

		p->pwr = r->spm + 0x360 + 4 * i;
		p->bit = BIT(24 + i);
		p->first = BIT(18 + i * 2);
		p->second = BIT(19 + i * 2);
		p->core = devm_ioremap(dev, 0x1a030000 + i * 0x20000, 0x8000);
		p->cg = devm_ioremap(dev, 0x1a04f000 + i * 0x20000, 0x1000);
		if (!p->cg || !p->core)
			return -ENOMEM;
	}
	r->raw = s;
	return 0;
}

static ssize_t raw_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cam *cam = dev_get_drvdata(dev);
	struct receiver *r = cam->receiver;
	struct cam_raw *s = r->raw;
	int n, i;

	if (!s)
		return -ENODEV;
	guard(mutex)(&cam->lock);
	n = sysfs_emit(buf, "progress=%u result=%d cycles=%u checked=%u mask=%u islands=%u blocked=%x\n",
		       s->stage, s->last, s->runs, s->qualified, s->mask,
		       r->owned_raw >> 24, (u32)(readl(r->infra + 0x2d0) & RAW_ISOLATE) >> 18);
	for (i = 0; i < ARRAY_SIZE(s->pipe); i++) {
		struct isp_island *p = &s->pipe[i];

		n += sysfs_emit_at(buf, n, "raw=%d spm=%x initial=%x cg=%x en=%x dma=%x,%x start=%x mode=%x vf=%x\n",
				   i, readl(p->pwr), p->initial, p->clock, p->en,
				   p->dma[0], p->dma[1], p->idle, p->sen, p->vf);
	}
	return n;
}

static ssize_t raw_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	struct cam *cam = dev_get_drvdata(dev);
	struct receiver *r = cam->receiver;
	struct cam_raw *s = r->raw;
	int rc;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!s || !sysfs_streq(buf, "test"))
		return -EINVAL;
	guard(mutex)(&cam->lock);
	if (!r->mdp->test_ok || r->armed || r->held || r->sen_users || r->kd_users ||
	    r->cal_users || cam->fault || s->qualified)
		return -EBUSY;
	rc = raw_trial(s);
	if (!rc)
		rc = raw_trial(s);
	s->last = rc;
	s->qualified = !rc;
	return rc ? rc : count;
}
static struct device_attribute dev_attr_raw = __ATTR(raw, 0600, raw_show, raw_store);
#endif
