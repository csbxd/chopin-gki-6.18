/* SPDX-License-Identifier: GPL-2.0-only */
/* Single camera test-pattern output. Use the three actual GCE-M hardware
 * events and ordered CPU writes to the validated preview units. No raw
 * GCE packets, physical address input, or synthetic fence completions.
 */
#ifndef CHOPIN_CAM_RUN_H
#define CHOPIN_CAM_RUN_H

static int preview_token(struct preview_link *l, u32 id, bool wait)
{
	int event, rc;
	u32 value;

	if (id != 14 && id != 43 && id != 33 &&
	    id != 2 && id != 16 && id != 21 && id != 35)
		return -EINVAL;
	event = chopin_gce_data.event[id];
	if (event < 0 || event >= 512)
		return -EINVAL;
	writel(event, l->gce + 0x60);
	if (wait) {
		rc = readl_poll_timeout(l->gce + 0x64, value, value == 1, 5, 125000);
		if (rc)
			return rc;
	}
	writel(event, l->gce + 0x68);
	return readl_poll_timeout(l->gce + 0x64, value, !value, 5, 1000);
}

static int preview_tile_step(struct preview_link *l, struct mdp_discovery *m,
			     const struct preview_key *key, const struct mdp_op *op)
{
	void __iomem *reg;
	u32 value;
	int rc;

	if (key->action == PV_CLEAR) {
		bool copy = key->offset == 2;

		if (key->offset == 16) {
			m->event = 16;
			return preview_token(l, 16, false);
		}
		/* Before the single-shot mutex trigger, discard any stale
		 * frame status. The initial event probe can see both EOFs set.
		 */
		m->event = copy ? 21 : 43;
		rc = preview_token(l, m->event, false);
		if (rc)
			return rc;
		m->event = copy ? 35 : 33;
		rc = preview_token(l, m->event, false);
		if (rc)
			return rc;
		m->event = key->offset;
		return preview_token(l, m->event, false);
	}
	if (key->action == PV_WAIT) {
		m->event = key->offset;
		rc = preview_token(l, key->offset, true);
		if (!rc && (key->offset == 33 || key->offset == 35))
			m->presented++;
		return rc;
	}
	if (key->unit >= ARRAY_SIZE(l->unit) || !l->unit[key->unit])
		return -EINVAL;
	reg = l->unit[key->unit] + key->offset;
	value = op->value;
	if (key->action != PV_FULL)
		value = (readl(reg) & ~op->mask) | (value & op->mask);
	writel(value, reg);
	return 0;
}

static int preview_run(struct preview_link *l, struct mdp_discovery *m,
		       const struct mdp_op *ops, u32 count)
{
	u32 prev, start = m->presented;
	bool copy = count == PV_COPY_COUNT;
	u32 tiles = copy ? PV_COPY_TILES : PV_TILES;
	int rc, i;

	if ((count < PV_COUNT || count > PV_COUNT + PV_MAX_EXTRA) && count != PV_COPY_COUNT)
		return -EINVAL;
	m->phase = 2;
	rc = preview_open(l);
	if (rc)
		return rc;
	m->phase = 3;
	prev = readl(l->gce + 0x60) & 0x3ff;
	if (l->sw_gate || preview_state(l))
		return preview_close(l) ?: -EHOSTDOWN;
	m->phase = 4;
	m->started++;
	m->event = 0;
	m->executed = 0;
	for (i = 0; i < count; ++i) {
		const struct preview_key *key = preview_job_key(i, count);

		m->bad_step = i + 1;
		if (!key) {
			rc = -EINVAL;
			break;
		}
		rc = preview_tile_step(l, m, key, ops + i);
		if (rc)
			break;
		m->executed++;
	}
	writel(prev, l->gce + 0x60);
	readl(l->gce + 0x64);
	if (!rc) {
		m->phase = 5;
		if (m->presented - start != tiles)
			rc = -EIO;
		else
			rc = preview_state(l);
	}
	if (rc) {
		/* Do not tear down any active DMA attachment on a lost
		 * completion. The owner can stop the sensor and reboot.
		 */
		m->aborted++;
		return rc;
	}
	m->bad_step = 0;
	m->phase = 6;
	return preview_close(l);
}

static int preview_submit(struct mdp_file *f, const struct mdp_submit *s,
			  const struct mdp_op *ops, void __user *data)
{
	struct mdp_discovery *m = f->m;
	struct receiver *r = m->r;
	struct preview_link *l = r->link;
	struct mdp_submit __user *u = data;
	bool copy = s->count == PV_COPY_COUNT;
	u64 id;
	int i, rc;

	if (!r->execute || !r->chart || !l || !l->verified || l->on || m->aborted ||
	    !r->streaming || !r->mode_set || r->held_slot || !r->held ||
	    r->width != 4624 || r->height != 3472 || !r->stream_on ||
	    !isp_ready(r) || !dip_live(r->dip) || !r->provider->running)
		return -EHOSTDOWN;
	m->attempts++;
	m->phase = 1;
	if (copy)
		rc = transfer_validate(f, s, ops, &m->bad_step);
	else
		rc = preview_validate(r->heap, s, ops, &m->bounds, &m->bad_step);
	if (rc)
		return rc;
	for (i = 0; i < ARRAY_SIZE(f->completed); i++)
		if (!f->completed[i])
			break;
	if (i == ARRAY_SIZE(f->completed))
		return -EAGAIN;
	rc = preview_run(l, m, ops, s->count);
	if (rc)
		return rc;
	if (copy) {
		int j;

		for (j = 0; j < ARRAY_SIZE(f->produced); j++)
			if (f->produced[j] == ops[47].value)
				f->produced[j] = 0;
	}
	id = ++m->sequence;
	if (!id)
		id = ++m->sequence;
	if (put_user(id, &u->job))
		return -EFAULT;
	f->completed[i] = id;
	m->phase = 7;
	return 0;
}

static int preview_result(struct receiver *r, char *buf, int n)
{
	struct mdp_discovery *m = r->discovery;

	if (!m)
		return 0;
	return sysfs_emit_at(buf, n, "mdp_run=%u attempts=%u phase=%u status=%d step=%u steps=%u started=%u eof=%u event=%u aborted=%u consumed=%u reads=%u ext=%u\n",
			     r->execute, m->attempts, m->phase, m->status, m->bad_step, m->executed,
			     m->started, m->presented, m->event, m->aborted, m->waits,
			     m->read_count, m->extension);
}
#endif
