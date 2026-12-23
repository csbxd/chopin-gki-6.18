/* SPDX-License-Identifier: GPL-2.0-only */
/* MT6893 MDP/DIP execution. FD-backed video jobs use the GCE-M queue
 * when present. Sensor jobs retain their ordered register sequence.
 * Both paths validate before execution and exclude the display engine.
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

#ifdef CHOPIN_MDP_GCE
#include "chopin-cam-async.h"
#endif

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
	    (!f->media && (!r->held || r->held_slot >= ARRAY_SIZE(sensors) || !r->stream_on ||
			   !isp_ready(r) || !dip_live(r->dip) || !r->provider->running)))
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
#ifdef CHOPIN_MDP_GCE
	if (f->media && l->client)
		return mdp_async_submit(f, u, ops, s->count, i);
#endif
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

/* MediaCodec supplies independent source/destination DMA-BUF descriptors.
 * Validate only those mappings, never the global camera IOVA cache. The
 * caller holds the camera lock throughout the synchronous transaction.
 */
static int mdp_codec_submit(struct mdp_file *f, const struct mdp_submit *s,
			    struct mdp_op *ops, void __user *data)
{
	struct mdp_discovery *m = f->m;
	struct cam_heap *h;
	struct cam_iova_item *e;
	struct {
		struct dma_buf *y, *c;
	} ufo[4] = {};
	bool rdma = false, wrot = false, eof = false;
	u32 i, j;
	int ret = -EINVAL;

	m->phase = 0;
	m->bad_step = 0;
	if (!m->r->live || !m->r->armed || !m->r->execute || m->aborted ||
	    m->r->cam->fault || !m->r->link || m->r->link->on || m->r->held)
		return -EBUSY;
	h = kzalloc(sizeof(*h), GFP_KERNEL);
	if (!h)
		return -ENOMEM;
	mutex_init(&h->map_lock);
	h->map_list = kcalloc(16, sizeof(*e), GFP_KERNEL);
	if (!h->map_list) {
		kfree(h);
		return -ENOMEM;
	}
	f->codec_job = h;
	for (i = 0; i < s->count; i++) {
		struct mdp_op *op = &ops[i];
		u16 eng = op->engine, off = op->offset;
		struct dma_buf *buf;

		m->bad_step = i + 1;
		ret = -EOPNOTSUPP;
		if (op->op == 14)
			continue;
		if (op->op >= 3 && op->op <= 5) {
			if (off > 61 || !mdp_event_allowed(off))
				goto out;
			if (op->op != 5 && mdp_event_is_eof(off))
				eof = true;
			continue;
		}
		if (eng > 31 || !m->r->link->unit[eng])
			goto out;
		if (op->op == 2)
			continue;
		if (op->op == 0) {
			if (mdp_is_dma_addr_reg(eng, off) && (op->value & op->mask))
				goto out;
			continue;
		}
		if (op->op != 8 || !mdp_is_dma_addr_reg(eng, off) ||
		    off >= 0xf30 || (eng > 4 && (eng < 17 || eng > 20)))
			goto out;
		buf = dma_buf_get(op->value);
		if (IS_ERR(buf)) {
			ret = PTR_ERR(buf);
			goto out;
		}
		/* SRC_END is an exclusive limit, never a fetch address. On
		 * MTK UFO the two planes alias a single DMA-BUF, and DpDriver
		 * may use the padded luma length for the chroma limit too.
		 * Bound only that limit to the end of the imported allocation.
		 * No source base, metadata pointer or WROT offset is relaxed.
		 */
		if (eng >= 1 && eng <= 4 && (off == 0x100 || off == 0x108 || off == 0x110)) {
			if (off == 0x108 && op->mask > buf->size &&
			    ufo[eng - 1].y == buf && ufo[eng - 1].c == buf &&
			    (u64)op->mask < 2ULL * buf->size)
				op->mask = buf->size;
			if (op->mask > buf->size) {
				dma_buf_put(buf);
				ret = -ERANGE;
				goto out;
			}
		} else if (op->mask >= buf->size) {
			dma_buf_put(buf);
			ret = -ERANGE;
			goto out;
		}
		for (j = 0; j < h->map_count; j++)
			if (h->map_list[j].buf == buf)
				break;
		if (j == h->map_count) {
			if (j >= 16 || buf->size > SZ_64M ||
			    h->map_bytes > SZ_256M - buf->size) {
				dma_buf_put(buf);
				ret = -E2BIG;
				goto out;
			}
			e = &h->map_list[j];
			ret = mdp_map_buf(m->r->mdp, buf, &e->map);
			if (ret) {
				dma_buf_put(buf);
				goto out;
			}
			e->buf = buf;
			h->map_bytes += buf->size;
			h->map_count++;
		} else {
			dma_buf_put(buf);
			e = &h->map_list[j];
		}
		if (lower_32_bits(e->map.start) > U32_MAX - op->mask) {
			ret = -ERANGE;
			goto out;
		}
		if (eng >= 1 && eng <= 4) {
			if (off == 0xf20)
				ufo[eng - 1].y = e->buf;
			else if (off == 0xf28)
				ufo[eng - 1].c = e->buf;
		}
		rdma |= eng >= 1 && eng <= 4;
		wrot |= eng >= 17 && eng <= 20;
		op->op = 0;
		op->value = lower_32_bits(e->map.start) + op->mask;
		op->mask = U32_MAX;
	}
	ret = -EINVAL;
	if (rdma && wrot && eof)
		ret = preview_submit(f, s, ops, data);
out:
	if (ret) {
		i = m->bad_step && m->bad_step <= s->count ? m->bad_step - 1 : 0;
		dev_warn_ratelimited(m->r->cam->dev,
			"codec mdp rc=%d phase=%u step=%u/%u op=%u eng=%u off=%x maps=%u flags=%llx reads=%u ext=%u\n",
			ret, m->phase, i + 1, s->count, ops[i].op, ops[i].engine,
			ops[i].offset, h->map_count, s->flags, s->reads, !!s->extension);
	}
	/* A queued job retains all DMA mappings until WAIT or file close. */
	if (!f->codec_job)
		return ret;
	f->codec_job = NULL;
	if (m->aborted && m->r->link->on) {
		/* Timed-out DMA must never be detached while hardware is live. */
		m->stalled_codec = h;
		return ret;
	}
	cam_heap_unmap(h);
	kfree(h->map_list);
	kfree(h);
	return ret;
}

static int preview_result(struct receiver *r, char *buf, int n)
{
	struct mdp_discovery *m = r->discovery;
	int start = n;

	if (!m)
		return 0;
#ifdef CHOPIN_MDP_GCE
	n += sysfs_emit_at(buf, n, "mdp_gce=%u queued=%u done=%u live=%u peak=%u failed=%u\n",
			   !!r->link->client, m->async_queued, m->async_done, m->async_live,
			   m->async_peak, m->async_failed);
#endif
	n += sysfs_emit_at(buf, n, "mdp_run=%u attempts=%u phase=%u status=%d step=%u steps=%u started=%u eof=%u event=%u aborted=%u consumed=%u reads=%u ext=%u\n",
			     r->execute, m->attempts, m->phase, m->status, m->bad_step, m->executed,
			     m->started, m->presented, m->event, m->aborted, m->waits,
			     m->read_count, m->extension);
	return n - start;
}
#endif
