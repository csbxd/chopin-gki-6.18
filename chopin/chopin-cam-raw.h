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
	struct platform_device *route[4];
	void __iomem *larb[4];
	u32 endpoints, port_count, route_stage;
	int route_error;
	bool routes_ok;
	void __iomem *panel[2], *smi0, *m4u0;
	u32 display_gates, display_route, display_irq;
	bool display_sampled, display_table, shared_table, display_direct;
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
	bool dis_resumed = r->cam->pm_suspended_live &&
			   r->raw_isolation == (RAW_ISOLATE & ~GENMASK(21, 20));
	int i, j, rc;

	s->mask = 0;
	s->stage = 2;
	if (!r->mdp->test_ok || !r->mdp->pm_on || r->owned_raw || !mdp_powered(r) ||
	    (!cold && !dis_resumed && r->raw_isolation != RAW_ISOLATE))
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

/* The port-416 endpoint already owns a group in region 2. Attach A, C
 * and the display-side camera clients only after the idle power checks.
 */
static void raw_drop_endpoint(void *p)
{
	struct platform_device *pdev = p;

	of_platform_device_destroy(&pdev->dev, NULL);
}

static int raw_attach_one(struct cam_raw *s, unsigned int i)
{
	struct cam_mdp *m = s->r->mdp;
	struct device *parent = s->r->cam->dev;
	static const char *const names[] = {
		"raw-a-dma", "raw-c-dma", "raw-b-dma", "camsv-dma"
	};
	struct platform_device *pdev = s->route[i];
	struct device_node *node;
	int rc;

	BUILD_BUG_ON(ARRAY_SIZE(names) != ARRAY_SIZE(s->route));
	s->route_stage = 10 + i * 10;
	if (!pdev) {
		node = of_get_child_by_name(parent->of_node, names[i]);
		if (!node)
			return -ENODEV;
		pdev = of_platform_device_create(node, NULL, parent);
		of_node_put(node);
		if (!pdev)
			return -ENODEV;
		rc = devm_add_action_or_reset(parent, raw_drop_endpoint, pdev);
		if (rc)
			return rc;
		s->route[i] = pdev;
	}
	s->route_stage++;
	if (platform_get_drvdata(pdev) != m || !mdp_domain(&pdev->dev) ||
	    mdp_domain(&pdev->dev) != mdp_domain(&m->endpoint->dev))
		return -EXDEV;
	s->route_stage++;
	rc = pm_runtime_resume_and_get(&pdev->dev);
	if (rc < 0)
		return rc;
	s->endpoints |= BIT(i);
	return 0;
}

static int raw_routes_put(struct cam_raw *s)
{
	struct cam_mdp *m = s->r->mdp;
	int i, rc = 0;

	m->raw_clients = NULL;
	for (i = ARRAY_SIZE(s->route) - 1; i >= 0; --i) {
		if (s->endpoints & BIT(i)) {
			int ret = pm_runtime_put_sync_suspend(&s->route[i]->dev);

			s->endpoints &= ~BIT(i);
			if (ret < 0)
				rc = ret;
		}
	}
	for (i = RAW_A_APB;
	     i < (of_property_read_bool(of_root, "xiaomi,chopin-native-drm") ?
		  DISP_INFRA : K10A_MDP_CLOCKS);
	     i++) {
		int retry;

		for (retry = 0; retry < 150 && (READ_ONCE(m->gates[i].voting) ||
		     READ_ONCE(m->gates[i].owned)); ++retry)
			usleep_range(1000, 1500);
		if (READ_ONCE(m->gates[i].voting) || READ_ONCE(m->gates[i].owned))
			rc = -EBUSY;
	}
	if (rc)
		s->r->cam->fault = true;
	return rc;
}

/* Both inherited scanout readers must remain untranslated. Do not
 * export addresses. Compare table ownership only while the clocks are
 * live. MMU initialization and all DMA mappings belong to the ACK.
 */
static int raw_display_check(struct cam_raw *s, bool attached)
{
	struct cam_mdp *m = s->r->mdp;
	u32 table;

	s->display_sampled = false;
	/* When DIS MTCMOS is powered off (screen off / suspend), never touch
	 * 0x1411xxxx display registers or fail teardown.
	 */
	if (of_property_read_bool(of_root, "xiaomi,chopin-native-drm") &&
	    (!(readl(s->r->spm + 0x16c) & BIT(20)) ||
	     !(readl(s->r->spm + 0x170) & BIT(20))))
		return 0;
	if (!display_bus_ready(m))
		return -EHOSTDOWN;
	s->display_gates = readl(m->display + 0x110) &
			   (BIT(19) | BIT(23) | BIT(27) | BIT(31));
	s->display_route = readl(s->smi0 + 0x220);
	s->display_irq = readl(s->m4u0 + 0x124);
	table = readl(s->m4u0);
	s->display_table = !!table;
	s->shared_table = table && table == readl(m->iommu);
	s->display_direct = !((readl(s->panel[0] + 0x398) |
			       readl(s->panel[1] + 0x398)) & 0xff01);
	s->display_sampled = true;
	if (of_property_read_bool(of_root, "xiaomi,chopin-native-drm")) {
		if (s->display_gates)
			return -EBUSY;
		return s->shared_table && s->display_irq == 0x3fff ? 0 : -EIO;
	}
	if (s->display_gates || s->display_route || !s->display_direct)
		return -EBUSY;
	if (attached)
		return s->shared_table && s->display_irq == 0x3fff ? 0 : -EIO;
	return table || s->display_irq ? -EBUSY : 0;
}

static int raw_routes_get(struct cam_raw *s, bool test)
{
	struct cam_mdp *m = s->r->mdp;
	int i, port, rc;

	if (s->r->owned_raw != CAM_RAW || !s->qualified || !m->pm_on || s->endpoints)
		return -EBUSY;
	s->route_stage = 1;
	s->port_count = 0;
	for (port = 0; port <= 8; ++port) {
		if ((readl(m->larb + 0x380 + port * 4) & 0xff01) != 0xaa01)
			return -ENXIO;
		s->port_count++;
	}
	for (i = 0; i < ARRAY_SIZE(s->route); i++) {
		if (i == 2) {
			rc = raw_display_check(s, !!s->route[2]);
			if (rc)
				goto unwind;
		}
		rc = raw_attach_one(s, i);
		if (rc)
			goto unwind;
		s->route_stage++;
		if (i >= 2) {
			rc = raw_display_check(s, true);
			if (rc)
				goto unwind;
		}
		if (i == 3 ? (readl(s->r->cg) & BIT(2)) :
		    !READ_ONCE(m->gates[RAW_A_SMI + 2 * i].voting)) {
			rc = -EHOSTDOWN;
			goto unwind;
		}
		for (port = 0; port < (i == 3 ? 4 : 17); port++) {
			u32 val = readl(s->larb[i] + 0x380 + port * 4);

			if ((val & 0xff01) != 0xaa01) {
				rc = -EIO;
				goto unwind;
			}
			s->port_count++;
		}
		if (test) {
			s->route_stage++;
			rc = mdp_test_for(m, &s->route[i]->dev);
			if (rc)
				goto unwind;
		}
	}
	rc = raw_display_check(s, true);
	if (rc)
		goto unwind;
	s->route_stage = 50;
	m->raw_clients = s->route;
	return 0;
unwind:
	return raw_routes_put(s) ?: rc;
}

static int raw_session_stop(struct cam_raw *s)
{
	struct cam_mdp *m = s->r->mdp;
	int rc = 0;

	if (s->endpoints)
		rc = raw_routes_put(s) ?: raw_display_check(s, true);
	if (s->r->owned_raw && !s->r->cam->fault)
		rc = raw_down(s) ?: rc;
	if (!s->r->cam->fault && !s->r->owned_raw) {
		rc = mdp_endpoint_stop(m) ?: rc;
		rc = mdp_quiesce(m) ?: rc;
	}
	if (s->r->cam->fault)
		return rc ?: -EIO;
	if (!rc)
		s->stage = 0;
	return rc;
}

static int raw_session_start(struct cam_raw *s, bool test)
{
	struct cam_mdp *m = s->r->mdp;
	int rc;

	if (!s->qualified || (!test && !s->routes_ok))
		return -EHOSTDOWN;
	rc = mdp_wake(m);
	if (rc)
		return rc;
	rc = mdp_endpoint_start(m);
	if (!rc)
		rc = raw_up(s);
	if (!rc)
		rc = raw_routes_get(s, test);
	if (rc || test)
		rc = raw_session_stop(s) ?: rc;
	return rc;
}

static int raw_route_trial(struct cam_raw *s)
{
	return raw_session_start(s, true);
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
	s->larb[0] = devm_ioremap(dev, 0x1a00f000, 0x1000);
	s->larb[1] = devm_ioremap(dev, 0x1a011000, 0x1000);
	s->larb[2] = devm_ioremap(dev, 0x1a010000, 0x1000);
	s->larb[3] = devm_ioremap(dev, 0x1a002000, 0x1000);
	s->panel[0] = devm_ioremap(dev, 0x14118000, 0x1000);
	s->panel[1] = devm_ioremap(dev, 0x14119000, 0x1000);
	s->smi0 = devm_ioremap(dev, 0x1411f000, 0x1000);
	s->m4u0 = devm_ioremap(dev, 0x1411a000, 0x1000);
	if (!s->larb[0] || !s->larb[1] || !s->larb[2] || !s->larb[3] ||
	    !s->panel[0] || !s->panel[1] || !s->smi0 || !s->m4u0)
		return -ENOMEM;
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
	n += sysfs_emit_at(buf, n, "routes=%u ports=%u refs=%u stage=%u error=%d\n",
			   s->routes_ok, s->port_count, s->endpoints, s->route_stage, s->route_error);
	n += sysfs_emit_at(buf, n, "display_checked=%u gates=%x bus=%x irq=%x table=%u shared=%u direct=%u\n",
			   s->display_sampled, s->display_gates, s->display_route,
			   s->display_irq, s->display_table,
				   s->shared_table, s->display_direct);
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
	if (!s)
		return -EINVAL;
	guard(mutex)(&cam->lock);
	if (!r->mdp->test_ok || r->armed || r->held || r->sen_users || r->kd_users ||
	    r->cal_users || cam->fault)
		return -EBUSY;
	if (sysfs_streq(buf, "routes") && s->qualified && !s->routes_ok) {
		rc = raw_route_trial(s);
		s->route_error = rc;
		s->routes_ok = !rc;
		return rc ? rc : count;
	}
	if (!sysfs_streq(buf, "test") || s->qualified)
		return -EINVAL;
	rc = raw_trial(s);
	if (!rc)
		rc = raw_trial(s);
	s->last = rc;
	s->qualified = !rc;
	return rc ? rc : count;
}
static struct device_attribute dev_attr_raw = __ATTR(raw, 0600, raw_show, raw_store);
#endif
