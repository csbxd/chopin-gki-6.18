/* SPDX-License-Identifier: GPL-2.0-only */
/* Validated MT6893 MDP/DIP execution using real GCE-M hardware events and
 * ordered CPU register writes. No raw GCE command buffers, no physical
 * address input, no display register or display event access.
 */
#ifndef CHOPIN_CAM_RUN_H
#define CHOPIN_CAM_RUN_H

static int preview_token(struct preview_link *l, u32 id, bool wait, bool clear)
{
	int event, rc;
	u32 value;

	if (!mdp_event_allowed(id))
		return -EINVAL;
	event = chopin_gce_data.event[id];
	writel(event, l->gce + 0x60);
	if (wait) {
		rc = readl_poll_timeout(l->gce + 0x64, value, value == 1, 5, 2000);
		if (rc)
			rc = readl_poll_timeout(l->gce + 0x64, value, value == 1, 60, 498000);
		if (rc)
			return rc;
	}
	if (!clear)
		return 0;
	writel(event, l->gce + 0x68);
	return readl_poll_timeout(l->gce + 0x64, value, !value, 5, 1000);
}

static int preview_exec_op(struct preview_link *l, struct mdp_file *f,
			   const struct mdp_op *op)
{
	struct mdp_discovery *m = f->m;
	void __iomem *reg;
	u32 value, *slot;
	int rc;

	switch (op->op) {
	case 0: /* WRITE */
		if (op->engine >= ARRAY_SIZE(l->unit) || !l->unit[op->engine])
			return -EINVAL;
		reg = l->unit[op->engine] + op->offset;
		value = op->value;
		if (op->mask != U32_MAX)
			value = (readl(reg) & ~op->mask) | (value & op->mask);
		writel(value, reg);
		return 0;
	case 1: /* READ -> private readback slot */
		if (op->engine >= ARRAY_SIZE(l->unit) || !l->unit[op->engine] ||
		    !mdp_slot_ptr(f, op->value, &slot))
			return -EINVAL;
		*slot = readl(l->unit[op->engine] + op->offset);
		return 0;
	case 2: /* POLL */
		if (op->engine >= ARRAY_SIZE(l->unit) || !l->unit[op->engine])
			return -EINVAL;
		reg = l->unit[op->engine] + op->offset;
		rc = readl_poll_timeout(reg, value,
					(value & op->mask) == (op->value & op->mask),
					5, 2000);
		if (rc)
			rc = readl_poll_timeout(reg, value,
						(value & op->mask) == (op->value & op->mask),
						60, 498000);
		return rc;
	case 3: /* WAIT */
	case 4: /* WAIT_NO_CLEAR */
		m->event = op->offset;
		rc = preview_token(l, op->offset, true, op->op == 3);
		if (!rc && mdp_event_is_eof(op->offset))
			m->presented++;
		return rc;
	case 5: /* CLEAR */
		if (mdp_sync_token_allowed(op->offset))
			return 0;
		m->event = op->offset;
		return preview_token(l, op->offset, false, true);
	case 6: /* SET */
	case 7: /* ACQUIRE */
		return mdp_sync_token_allowed(op->offset) ? 0 : -EINVAL;
	case 9: { /* WRITE_FROM_REG */
		u16 src_off = op->value & 0xffff;
		u16 src_eng = op->value >> 16;

		if (op->engine >= ARRAY_SIZE(l->unit) || !l->unit[op->engine] ||
		    src_eng >= ARRAY_SIZE(l->unit) || !l->unit[src_eng])
			return -EINVAL;
		value = readl(l->unit[src_eng] + src_off);
		writel(value, l->unit[op->engine] + op->offset);
		return 0;
	}
	case 14: /* NOP */
		return 0;
	default:
		return -EOPNOTSUPP;
	}
}

static int preview_run(struct preview_link *l, struct mdp_file *f,
		       const struct mdp_op *ops, u32 count)
{
	struct mdp_discovery *m = f->m;
	u32 cleared[4] = {};
	u32 prev;
	int rc = 0;
	u32 i;

	if (!count || count > MDP_MAX_OPS)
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
	/* Discard stale state on only the validated hardware events referenced
	 * by this job before triggering any engine or mutex.
	 */
	for (i = 0; i < count; ++i) {
		u32 ev = ops[i].offset;

		if ((ops[i].op == 3 || ops[i].op == 4 || ops[i].op == 5) &&
		    ev < 128 && !(cleared[ev >> 5] & BIT(ev & 31))) {
			m->bad_step = i + 1;
			m->event = ev;
			rc = preview_token(l, ev, false, true);
			if (rc)
				break;
			cleared[ev >> 5] |= BIT(ev & 31);
		}
	}
	for (i = 0; !rc && i < count; ++i) {
		m->bad_step = i + 1;
		rc = preview_exec_op(l, f, ops + i);
		if (rc)
			break;
		m->executed++;
	}
	writel(prev, l->gce + 0x60);
	readl(l->gce + 0x64);
	if (!rc) {
		m->phase = 5;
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
	bool hold_mss = false, hold_msf = false;
	u64 id;
	u32 k;
	int i, rc;

	if (!r->execute || (!r->chart && !r->live) || !l || !l->verified || l->on || m->aborted ||
	    !r->held || r->held_slot >= ARRAY_SIZE(sensors) || !r->stream_on ||
	    !isp_ready(r) || !dip_live(r->dip) || !r->provider->running)
		return -EHOSTDOWN;
	m->attempts++;
	m->phase = 1;
	rc = mdp_validate_job(f, s, ops, &m->bad_step);
	if (rc)
		return rc;
	for (i = 0; i < ARRAY_SIZE(f->completed); i++)
		if (!f->completed[i])
			break;
	if (i == ARRAY_SIZE(f->completed))
		return -EAGAIN;
	for (k = 0; k < s->count; k++) {
		u8 op = ops[k].op;

		if ((!op && ops[k].engine == 32) ||
		    (op >= 5 && op <= 7 && ops[k].offset == 666))
			hold_msf = true;
		if ((!op && ops[k].engine == 33) ||
		    (op >= 5 && op <= 7 && ops[k].offset == 665))
			hold_mss = true;
	}
	if ((hold_mss || hold_msf) && !mfb_powered(r))
		return -EHOSTDOWN;
	if (hold_mss && r->mfb)
		mutex_lock(&r->mfb->mss_lock);
	if (hold_msf && r->mfb)
		mutex_lock(&r->mfb->msf_lock);
	rc = preview_run(l, f, ops, s->count);
	if (hold_msf && r->mfb)
		mutex_unlock(&r->mfb->msf_lock);
	if (hold_mss && r->mfb)
		mutex_unlock(&r->mfb->mss_lock);
	if (rc)
		return rc;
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
