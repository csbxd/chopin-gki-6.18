/* SPDX-License-Identifier: GPL-2.0-only */
/* Native ISP6s bookkeeping. No address from the HAL is written to the
 * hardware here. Only the DMA API establishes device mappings.
 */
#ifndef CHOPIN_CAM_QUEUE_H
#define CHOPIN_CAM_QUEUE_H
struct cq_buffer_ctrl {
	u32 action, source, stream, pad;
	u64 data, extra, enables;
};
struct cq_buffer_id {
	u32 node, channel;
	s32 fd;
	u32 pad;
	u64 dma, va;
	u32 size;
	u8 name[64];
};
struct cq_note {
	u32 path[3][3], exposures, count;
};
struct cq_pin {
	struct dma_buf *buf;
	u32 node, channel, refs;
	s32 fd;
};
struct isp_buffers {
	struct cq_pin pin[1024];
	u32 active[11];
	u32 virtual_count[3];
	struct cq_note last;
	u32 changes, clears, notes, imports, releases, held, errors;
	u32 replacements;
	int error;
};
#define K10A_ISP_BUFFER	    _IOWR('k', 5, struct cq_buffer_ctrl)
#define K10A_ISP_IMPORT	    _IOW('k', 27, struct cq_buffer_id)
#define K10A_ISP_FREE	    _IOW('k', 28, struct cq_buffer_id)
#define K10A_ISP_FREE_NODE  _IOW('k', 30, u32)
#define K10A_ISP_NOTE	    _IOWR('k', 44, unsigned long)

static int isp_buffer_control(struct receiver *r, void __user *data)
{
	struct cq_buffer_ctrl ctrl;
	struct isp_buffers *b = r->buffers;
	struct isp_event_queue *q;
	u8 state[32];
	u32 mask = 0;
	int i;

	if (copy_from_user(&ctrl, data, sizeof(ctrl)))
		return -EFAULT;
	if (ctrl.source >= K10A_ISP_LINES || ctrl.stream >= 32)
		return -EINVAL;
	q = &r->irq->source[ctrl.source].queue;
	if (ctrl.action == 1) {
		b->active[ctrl.source] &= ~BIT(ctrl.stream);
		if (!(b->active[ctrl.source] & (ctrl.source < 3 ? BIT(0) | BIT(2) : BIT(0)))) {
			for (i = 0; i < ISP6S_KEYS; ++i) {
				atomic_set(&q->status[0][i], 0);
				atomic_set(&q->status[1][i], 0);
			}
			atomic_set(&q->sof, 0);
		}
		b->clears++;
		return 0;
	}
	if (ctrl.action)
		return -EINVAL;
	if (copy_from_user(state, u64_to_user_ptr(ctrl.enables), sizeof(state)))
		return -EFAULT;
	for (i = 0; i < ARRAY_SIZE(state); ++i)
		if (state[i])
			mask |= BIT(i);
	b->active[ctrl.source] = mask;
	b->changes++;
	return 0;
}

static void isp_drop_pin(struct isp_buffers *b, struct cq_pin *p)
{
	dma_buf_put(p->buf);
	b->held--;
	b->releases += p->refs;
	memset(p, 0, sizeof(*p));
}

static void isp_unpin(struct isp_buffers *b, int node)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(b->pin); ++i) {
		struct cq_pin *p = &b->pin[i];

		if (p->buf && (node < 0 || p->node == node))
			isp_drop_pin(b, p);
	}
	if (node < 0) {
		memset(b->active, 0, sizeof(b->active));
		memset(b->virtual_count, 0, sizeof(b->virtual_count));
		memset(&b->last, 0, sizeof(b->last));
	}
}

static int isp_pin_id(struct isp_buffers *b, void __user *data, bool add)
{
	struct cq_buffer_id req;
	struct cq_pin *free = NULL, *old = NULL;
	struct dma_buf *buf = NULL;
	int i;

	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	if (req.node >= 18 || req.channel >= 77 || req.fd < 0)
		return -EINVAL;
	for (i = 0; i < ARRAY_SIZE(b->pin); ++i) {
		struct cq_pin *p = &b->pin[i];

		if (!p->buf) {
			if (!free)
				free = p;
			continue;
		}
		if (p->fd != req.fd || p->channel != req.channel || p->node != req.node)
			continue;
		if (!add) {
			if (p->refs == 1) {
				isp_drop_pin(b, p);
			} else {
				p->refs--;
				b->releases++;
			}
			return 0;
		}
		buf = dma_buf_get(req.fd);
		if (IS_ERR(buf))
			return PTR_ERR(buf);
		if (buf != p->buf) {
			/* The HAL closed an fd and reused its number. Retain the
			 * old object until node teardown in case DMA is pending.
			 */
			old = p;
			continue;
		}
		dma_buf_put(buf);
		if (p->refs == U32_MAX)
			return -EOVERFLOW;
		p->refs++;
		b->imports++;
		return 0;
	}
	if (!add || !free) {
		/* Reclaim stale replaced (fd == -1) slots on this node if table is full. */
		if (add && !free) {
			for (i = 0; i < ARRAY_SIZE(b->pin); ++i) {
				struct cq_pin *p = &b->pin[i];

				if (p->buf && p->fd < 0 && p->node == req.node) {
					isp_drop_pin(b, p);
					free = p;
					break;
				}
			}
		}
		if (!add || !free) {
			if (buf)
				dma_buf_put(buf);
			return add ? -ENOSPC : -ENOENT;
		}
	}
	if (!buf)
		buf = dma_buf_get(req.fd);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	if (!buf->size || buf->size > SZ_64M || !buf->exp_name ||
	    (strcmp(buf->exp_name, "system") && strcmp(buf->exp_name, "system-uncached"))) {
		dma_buf_put(buf);
		return -EOPNOTSUPP;
	}
	if (old) {
		old->fd = -1;
		b->replacements++;
	}
	*free = (struct cq_pin){ .buf = buf, .node = req.node, .channel = req.channel,
				 .fd = req.fd, .refs = 1 };
	b->imports++;
	b->held++;
	return 0;
}

static bool cq_mapped(struct cam_heap *h, u32 low)
{
	int i;

	if (!low)
		return true;
	for (i = 0; i < h->map_count; i++) {
		struct cam_iova_item *e = h->map_list + i;
		u32 start = lower_32_bits(e->map.start);

		if (e->region == 0 && low >= start && low - start < e->buf->size)
			return true;
	}
	return false;
}

static int isp_note_cq(struct receiver *r, void __user *data)
{
	struct cq_note note;
	unsigned int i;

	if (copy_from_user(&note, data, sizeof(note)))
		return -EFAULT;
	if (note.exposures > 3)
		return -EINVAL;
	guard(mutex)(&r->heap->map_lock);
	for (i = 0; i < ARRAY_SIZE(note.path); ++i) {
		const u32 *p = note.path[i];

		if (!p[1] && !p[2])
			continue;
		if (p[0] < 7 || p[0] > 9 || !cq_mapped(r->heap, p[1]) || !cq_mapped(r->heap, p[2]))
			return -ERANGE;
	}
	r->buffers->last = note;
	r->buffers->notes++;
	return 0;
}

static int isp_buffer_ioctl(struct receiver *r, unsigned int cmd, void __user *arg)
{
	struct isp_buffers *b = r->buffers;
	u32 node;
	int rc;

	switch (cmd) {
	case K10A_ISP_BUFFER:
		rc = isp_buffer_control(r, arg);
		break;
	case K10A_ISP_IMPORT:
	case K10A_ISP_FREE:
		rc = isp_pin_id(b, arg, cmd == K10A_ISP_IMPORT);
		break;
	case K10A_ISP_FREE_NODE:
		if (get_user(node, (u32 __user *)arg))
			return -EFAULT;
		if (node >= 18)
			return -EINVAL;
		isp_unpin(b, node);
		return 0;
	case K10A_ISP_NOTE:
		rc = isp_note_cq(r, arg);
		break;
	default:
		return -ENOTTY;
	}
	if (rc) {
		b->error = rc;
		b->errors++;
	}
	return rc;
}

static int isp_buffer_stats(struct receiver *r, char *buf, int n)
{
	struct isp_buffers *b = r->buffers;

	if (!b)
		return 0;
	return sysfs_emit_at(buf, n,
		"isp_owned=%u imports=%u releases=%u changes=%u clears=%u notes=%u errors=%u last=%d replaced=%u\n",
		b->held, b->imports, b->releases, b->changes, b->clears, b->notes, b->errors,
		b->error, b->replacements);
}
#endif
