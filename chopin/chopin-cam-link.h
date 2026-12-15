/* SPDX-License-Identifier: GPL-2.0-only */
/* MT6893 single tiled preview path. MDPSYS, IMG1 and GCE-M are
 * independent of the physical display and its command engine.
 */
#ifndef CHOPIN_CAM_LINK_H
#define CHOPIN_CAM_LINK_H

struct preview_link {
	struct receiver *r;
	void __iomem *unit[38], *gce;
	u32 held[4], infra, initial[4], saved_infra;
	u32 threads, sw_gate, pending, rot, mutex, paths, trials, stage;
	int last;
	bool on, verified;
};

#define LINK_INFRA	(BIT(9) | BIT(27))
/* Even preview and transfer lanes, COLOR0 and hardware mutexes,
 * CAMIN, IMG0 async and the IMG1 MSFDL port in the MFB clock group.
 */
static const u32 link_masks[] = {
	GENMASK(15, 4),
	BIT(5), BIT(0), BIT(6)
};

static void __iomem *link_gate(struct preview_link *l, int i)
{
	return i == 3 ? l->unit[34] : l->unit[0] + 0x100 + 16 * i;
}

static bool preview_powered(struct preview_link *l)
{
	struct receiver *r = l->r;
	struct image_bus *b = r->images;

	return b->output_on && b->output_count == 2 && b->output_port == 0xaa01 &&
	       dip_powered(r) && (readl(b->output_larb + 0x388) & 0xff01) == 0xaa01 &&
	       (readl(b->output_larb + 0x384) & 0xff01) == 0xaa01 &&
	       (readl(b->output_larb + 0x38c) & 0xff01) == 0xaa01;
}

static int preview_state(struct preview_link *l)
{
	int i;

	if (!preview_powered(l) || readl(l->r->infra + 0x90) & LINK_INFRA)
		return -EHOSTDOWN;
	for (i = 0; i < ARRAY_SIZE(link_masks); i++)
		if (readl(link_gate(l, i)) & link_masks[i])
			return -EHOSTDOWN;
	l->rot = (readl(l->unit[17] + 0x7c) & 1) |
		 ((readl(l->unit[19] + 0x7c) & 1) << 1) | ((readl(l->unit[3]) & 1) << 2);
	l->mutex = (readl(l->unit[31] + 0x20) & 1) | ((readl(l->unit[31] + 0xe0) & 1) << 1);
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

/* Observe only the hardware events used by these paths. No thread
 * submission or token modification. Restore the selector before return.
 */
static int preview_observe(struct preview_link *l)
{
	const u32 ids[] = { 14, 43, 33, 2, 16, 21, 35 };
	u32 prev = readl(l->gce + 0x60) & 0x3ff;
	int rc = 0, i;

	l->pending = 0;
	l->paths = 0;
	for (i = 0; i < ARRAY_SIZE(ids); i++) {
		int event = chopin_gce_data.event[ids[i]];
		u32 val;

		if (event < 0 || event >= 512) {
			rc = -EINVAL;
			break;
		}
		writel(event, l->gce + 0x60);
		val = readl(l->gce + 0x64);
		if (val > 1) {
			rc = -EIO;
			break;
		}
		l->pending |= val << i;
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
	    r->cam->fault || atomic_read(&r->heap->clients))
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

static int preview_setup(struct receiver *r)
{
	static const u32 bases[38] = {
		[3] = 0x1f008000, [9] = 0x1f00e000, [15] = 0x1f014000,
		[19] = 0x1f018000, [23] = 0x1f01c000, [27] = 0x1f020000,
		[13] = 0x1f012000, [17] = 0x1f016000, [21] = 0x1f01a000,
		[25] = 0x1f01e000, [29] = 0x1f02c000, [31] = 0x1f001000,
		[32] = 0x15010000, [37] = 0x15028000,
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
	for (i = 0; i < ARRAY_SIZE(bases); i++) {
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
	return 0;
}

static int preview_stats(struct receiver *r, char *buf, int n)
{
	struct preview_link *l = r->link;

	if (!l)
		return 0;
	return sysfs_emit_at(buf, n, "preview_link=%u stage=%u last=%d on=%u trials=%u paths=%u rot=%u mutex=%u threads=%x gate=%u pending=%u infra=%x gates=%x,%x,%x,%x\n",
			     l->verified, l->stage, l->last, l->on, l->trials, l->paths,
			     l->rot, l->mutex, l->threads, l->sw_gate, l->pending, l->saved_infra,
			     l->initial[0], l->initial[1], l->initial[2], l->initial[3]);
}
#endif
