/* SPDX-License-Identifier: GPL-2.0-only */
/* MT6893 MDP/DIP camera post-processing link. MDPSYS, IMG1/IMG2 and GCE-M
 * are independent of the physical display and its command engine.
 */
#ifndef CHOPIN_CAM_LINK_H
#define CHOPIN_CAM_LINK_H

#define MDP_UNIT_COUNT 42

struct preview_link {
#ifdef CHOPIN_MDP_GCE
	const struct chopin_mdp_gce_ops *queue;
	struct cmdq_client *client;
	struct workqueue_struct *worker;
	const u32 *bases;
#endif
	struct receiver *r;
	void __iomem *unit[MDP_UNIT_COUNT], *gce;
	u32 held[5], infra, initial[5], saved_infra;
	u32 threads, sw_gate, pending, rot, mutex, paths, trials, stage;
	int last;
	bool on, verified;
};

#define LINK_INFRA	(BIT(9) | BIT(27))
/* Even and odd MDP engines + MUTEX0, CAMIN0..3 async bridges,
 * and IMG1/IMG2 MFB+MSS gates. Display clocks are never touched.
 */
static const u32 link_masks[5] = {
	GENMASK(30, 0),
	BIT(5) | BIT(6) | BIT(7) | BIT(9),
	BIT(0) | BIT(1) | BIT(8) | BIT(9),
	BIT(6) | BIT(8),
	BIT(6) | BIT(8),
};

static bool mdp_event_allowed(u32 id)
{
	int event;

	if (!((id <= 11) || (id >= 14 && id <= 17) || (id >= 19 && id <= 30) ||
	      (id >= 33 && id <= 36) || (id >= 43 && id <= 61) ||
	      (id >= 66 && id <= 117)))
		return false;
	event = chopin_gce_data.event[id];
	return event >= 0 && event < 512;
}

static inline bool mdp_sync_token_allowed(u32 id)
{
	return id == 665 || id == 666;
}

static inline bool mdp_event_is_eof(u32 id)
{
	return (id >= 33 && id <= 36) || (id >= 43 && id <= 61) ||
	       (id >= 70 && id <= 117);
}

static void __iomem *link_gate(struct preview_link *l, int i)
{
	if (i == 3)
		return l->unit[34];
	if (i == 4)
		return l->unit[38];
	return l->unit[0] + 0x100 + 16 * i;
}

static bool preview_powered(struct preview_link *l)
{
	struct receiver *r = l->r;
	struct image_bus *b = r->images;
	int lane, port;

	if (b->output_on != 3 || b->output_count != 2 || b->output_port != 0xaa01 ||
	    !dip_powered(r))
		return false;
	for (lane = 0; lane < 2; lane++)
		for (port = 0; port < 4; port++)
			if ((readl(b->output_larb[lane] + 0x380 + 4 * port) & 0xff01) != 0xaa01)
				return false;
	return true;
}

static int preview_state(struct preview_link *l)
{
	int i;

	if (!preview_powered(l) || readl(l->r->infra + 0x90) & LINK_INFRA)
		return -EHOSTDOWN;
	for (i = 0; i < ARRAY_SIZE(link_masks); i++)
		if (readl(link_gate(l, i)) & link_masks[i])
			return -EHOSTDOWN;
	l->rot = 0;
	for (i = 0; i < 4; i++) {
		if (readl(l->unit[17 + i] + 0x7c) & 1)
			l->rot |= BIT(i);
		if (readl(l->unit[1 + i]) & 1)
			l->rot |= BIT(4 + i);
	}
	l->mutex = 0;
	for (i = 0; i < 8; i++)
		if (readl(l->unit[31] + 0x20 + 0x20 * i) & 1)
			l->mutex |= BIT(i);
	l->threads = 0;
	for (i = 0; i < 24; ++i)
		if (readl(l->gce + 0x104 + i * 0x80) & 1)
			l->threads |= BIT(i);
	if (l->threads || l->rot || l->mutex)
		return -EBUSY;
	return dip_idle(l->r);
}

static int preview_close(struct preview_link *l)
{
	struct receiver *r = l->r;
	u32 val;
	int rc, i;

	if (!l->on)
		return 0;
	if (!preview_powered(l))
		goto stuck;
	for (i = ARRAY_SIZE(link_masks) - 1; i >= 0; --i) {
		if (!l->held[i])
			continue;
		rc = raw_clk(link_gate(l, i), l->held[i], false);
		if (rc)
			goto stuck;
		l->held[i] = 0;
	}
#ifdef CHOPIN_MDP_GCE
	if (l->client)
		l->queue->disable(l->client);
	else
#endif
	if (l->infra) {
		writel(l->infra, r->infra + 0x80);
		rc = readl_poll_timeout(r->infra + 0x90, val, (val & l->infra) == l->infra,
					5, 5000);
		if (rc)
			goto stuck;
		l->infra = 0;
	}
	l->on = false;
	return raw_display_check(r->raw, true);
stuck:
	r->cam->fault = true;
	return -EIO;
}

static int preview_open(struct preview_link *l)
{
	struct receiver *r = l->r;
	u32 val;
	int i, rc;

	if (l->on || !preview_powered(l) || dip_idle(r))
		return -EHOSTDOWN;
	l->stage = 1;
	l->on = true;
	l->infra = readl(r->infra + 0x90) & LINK_INFRA;
	l->saved_infra = l->infra;
#ifdef CHOPIN_MDP_GCE
	if (l->client)
		l->queue->enable(l->client);
	else
#endif
	if (l->infra) {
		writel(l->infra, r->infra + 0x84);
		rc = readl_poll_timeout(r->infra + 0x90, val, !(val & LINK_INFRA), 5, 5000);
		if (rc)
			goto undo;
	}
	l->stage++;
	l->sw_gate = !!(readl(l->gce + 0xf0) & BIT(16));
	for (i = 0; i < ARRAY_SIZE(link_masks); i++) {
		void __iomem *reg = link_gate(l, i);

		l->stage++;
		l->held[i] = readl(reg) & link_masks[i];
		l->initial[i] = l->held[i];
		rc = raw_clk(reg, l->held[i], true);
		if (rc)
			goto undo;
	}
	l->stage++;
	rc = preview_state(l);
	if (rc)
		goto undo;
	l->stage++;
	return 0;
undo:
	return preview_close(l) ?: rc;
}

/* Observe only the allowed camera/MDP/DIP hardware events. No thread
 * submission or token modification. Restore the selector before return.
 */
static int preview_observe(struct preview_link *l)
{
	u32 prev = readl(l->gce + 0x60) & 0x3ff;
	int rc = 0;
	u32 id;

	l->pending = 0;
	l->paths = 0;
	for (id = 0; id <= 117; id++) {
		int event;
		u32 val;

		if (!mdp_event_allowed(id))
			continue;
		event = chopin_gce_data.event[id];
		writel(event, l->gce + 0x60);
		val = readl(l->gce + 0x64);
		if (val > 1) {
			rc = -EIO;
			break;
		}
		if (val)
			l->pending++;
		l->paths++;
	}
	writel(prev, l->gce + 0x60);
	readl(l->gce + 0x64);
	return rc;
}

static int preview_trial(struct receiver *r)
{
	struct preview_link *l = r->link;
	int rc;

	if (!l || !r->dip || !r->dip->verified || r->armed || r->held || l->verified ||
	    r->cam->fault || READ_ONCE(r->heap->map_count) ||
	    (!r->heap->online && atomic_read(&r->heap->clients)))
		return -EBUSY;
	rc = raw_session_start(r->raw, false);
	if (rc)
		return rc;
	rc = image_start(r->images, false);
	if (!rc) {
		rc = preview_open(l);
		if (!rc) {
			rc = preview_observe(l);
			rc = preview_close(l) ?: rc;
		}
		if (!r->cam->fault)
			rc = image_stop(r->images) ?: rc;
	}
	if (!r->cam->fault && !r->owned_img)
		rc = raw_session_stop(r->raw) ?: rc;
	l->last = rc;
	l->trials++;
	if (!rc) {
		l->stage = 0;
		l->verified = true;
	}
	return rc;
}

#ifdef CHOPIN_MDP_GCE
static void mdp_gce_release(void *data)
{
	struct preview_link *l = data;

	if (l->worker)
		destroy_workqueue(l->worker);
	if (l->client)
		l->queue->destroy(l->client);
	if (l->queue)
		symbol_put(chopin_mdp_gce);
}

static int mdp_gce_setup(struct preview_link *l)
{
	struct device *dev = l->r->cam->dev;
	struct cmdq_client *cl;
	int rc;

	if (!of_property_present(dev->of_node, "mboxes"))
		return 0;
	l->queue = symbol_get(chopin_mdp_gce);
	if (!l->queue)
		return -EPROBE_DEFER;
	cl = l->queue->create(dev, 0);
	if (IS_ERR_OR_NULL(cl)) {
		rc = cl ? PTR_ERR(cl) : -EPROBE_DEFER;
		goto fail;
	}
	l->client = cl;
	l->worker = alloc_ordered_workqueue("chopin_mdp", WQ_HIGHPRI | WQ_MEM_RECLAIM);
	if (!l->worker) {
		rc = -ENOMEM;
		goto fail;
	}
	dev_info(dev, "MDP using GCE-M mailbox with ordered job completion\n");
	return devm_add_action_or_reset(dev, mdp_gce_release, l);
fail:
	mdp_gce_release(l);
	return rc;
}
#endif

static int preview_setup(struct receiver *r)
{
	static const u32 bases[MDP_UNIT_COUNT] = {
		[0] = 0x1f000000,
		[1] = 0x1f006000, [2] = 0x1f007000, [3] = 0x1f008000, [4] = 0x1f009000,
		[5] = 0x1f00a000, [6] = 0x1f00b000, [7] = 0x1f00c000, [8] = 0x1f00d000,
		[9] = 0x1f00e000, [10] = 0x1f00f000, [11] = 0x1f010000, [12] = 0x1f011000,
		[13] = 0x1f012000, [14] = 0x1f013000, [15] = 0x1f014000, [16] = 0x1f015000,
		[17] = 0x1f016000, [18] = 0x1f017000, [19] = 0x1f018000, [20] = 0x1f019000,
		[21] = 0x1f01a000, [22] = 0x1f01b000, [23] = 0x1f01c000, [24] = 0x1f01d000,
		[25] = 0x1f01e000, [26] = 0x1f01f000, [27] = 0x1f020000, [28] = 0x1f021000,
		[29] = 0x1f02c000, [30] = 0x1f02d000, [31] = 0x1f001000,
		[32] = 0x15010000, [33] = 0x15012000, [37] = 0x15028000, [41] = 0x15828000,
	};
	struct device *dev = r->cam->dev;
	struct preview_link *l;
	int i;

	BUILD_BUG_ON(ARRAY_SIZE(bases) != ARRAY_SIZE(l->unit));
	l = devm_kzalloc(dev, sizeof(*l), GFP_KERNEL);
	if (!l)
		return -ENOMEM;
	l->r = r;
	r->link = l;
	l->gce = devm_ioremap(dev, 0x10318000, 0x4000);
	if (!l->gce)
		return -ENOMEM;
	/* Unit zero uses the existing MDPSYS mapping. */
	for (i = 1; i < ARRAY_SIZE(bases); i++) {
		if (!bases[i])
			continue;
		l->unit[i] = devm_ioremap(dev, bases[i], 0x1000);
		if (!l->unit[i])
			return -ENOMEM;
	}
	l->unit[0] = r->mdp->mdp;
	l->unit[34] = r->images->unit[0].cg;
	l->unit[35] = r->images->unit[0].core;
	l->unit[36] = l->unit[35] + 0x1000;
	l->unit[38] = r->images->unit[1].cg;
	l->unit[39] = r->images->unit[1].core;
	l->unit[40] = l->unit[39] + 0x1000;
#ifdef CHOPIN_MDP_GCE
	l->bases = bases;
	return mdp_gce_setup(l);
#else
	return 0;
#endif
}

static int preview_stats(struct receiver *r, char *buf, int n)
{
	struct preview_link *l = r->link;

	if (!l)
		return 0;
	return sysfs_emit_at(buf, n, "preview_link=%u stage=%u last=%d on=%u trials=%u paths=%u rot=%u mutex=%u threads=%x gate=%u pending=%u infra=%x gates=%x,%x,%x,%x,%x\n",
			     l->verified, l->stage, l->last, l->on, l->trials, l->paths,
			     l->rot, l->mutex, l->threads, l->sw_gate, l->pending, l->saved_infra,
			     l->initial[0], l->initial[1], l->initial[2], l->initial[3], l->initial[4]);
}
#endif
