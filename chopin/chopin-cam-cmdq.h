/* SPDX-License-Identifier: GPL-2.0-only */
/* MT6893 MDP discovery, per-file readback storage, and validated
 * camera post-processing submission.
 */
#ifndef CHOPIN_CAM_CMDQ_H
#define CHOPIN_CAM_CMDQ_H

struct mdp_subsystem {
	u32 prefix;
	s32 id;
	u32 mask;
	char name[30];
};

struct mdp_info {
	s32 event[1023];
	struct mdp_subsystem subsys[44];
	u32 mutex_base;
};

#include "chopin-cmdq-data.h"

#define MDP_GET_CAPS	_IOW('x', 10, int)
#define MDP_GET_DATA	_IOW('x', 11, struct mdp_info)
#define MDP_CAP_WFE	BIT(0)
#define MDP_MAX_OPS	8192U

struct mdp_readback {
	u32 count, start;
};

struct mdp_read_readback {
	u32 count, pad;
	u64 ids, values;
};

struct mdp_submit {
	u64 records;
	u32 count, priority;
	u64 flags;
	u32 property_size, pad;
	u64 properties, extension;
	u32 reads, pad2;
	u64 read_info, job;
	u8 secure, reserved[263];
};

struct mdp_op {
	u8 op, pad;
	u16 engine, offset, reserved;
	u32 value, mask;
};

#define MDP_SUBMIT	_IOW('x', 20, struct mdp_submit)
#define MDP_RB_ALLOC	_IOW('x', 22, struct mdp_readback)
#define MDP_RB_FREE	_IOW('x', 23, struct mdp_readback)
#define MDP_RB_READ	_IOW('x', 24, struct mdp_read_readback)

struct mdp_wait {
	u64 job;
	u32 legacy, pad;
	u64 result;
	u32 count, pad2;
	u64 ids, values;
};
#define MDP_WAIT	_IOR('x', 21, struct mdp_wait)

struct preview_bounds {
	u32 stride, c_stride, tiles, format, checked, layout, last, cq;
	u32 w[3], h[3], y[3], c[3];
};

struct preview_scan {
	u32 base, chroma, third, offset, c_offset, target;
	struct preview_bounds b;
};

struct preview_input {
	u32 format, stride, c_stride, span[2], source[2], offset[2], width[2], height[2];
	u32 count, linked, output, separate;
};

#ifdef CHOPIN_MDP_GCE
#include "chopin-mdp-gce.h"
struct mdp_async_job;
#endif

struct mdp_discovery {
#ifdef CHOPIN_MDP_GCE
	u32 async_queued, async_done, async_failed, async_live, async_peak;
	struct mdp_async_job *stalled_job;
#endif
	struct cam_heap *stalled_codec;
	struct miscdevice misc;
	struct receiver *r;
	u32 opens, users, media_users, caps, reads, denied, last;
	u64 requests;
	u32 allocated, freed, live, max_words, failures;
	u32 submitted, meta_count, op_mask, rejected, job_size;
	u64 units, flags;
	u32 plan[448], plan_count;
	struct preview_bounds bounds;
	struct preview_input input;
	u32 phase, bad_step, executed, presented, waits, event, started;
	u32 aborted, attempts, read_count, extension;
	int status, rej_rc;
	u32 rej_step, rej_count, rej_reads, rej_op, rej_eng, rej_off, rej_val, rej_mask;
	u64 rej_flags;
	u64 sequence;
};

struct mdp_file {
#ifdef CHOPIN_MDP_GCE
	struct mdp_async_job *pending[32];
#endif
	bool media;
	u32 display_sid;
	struct cam_heap *codec_job;
	struct mdp_discovery *m;
	u64 completed[32];
	u32 last_output, produced[32], next;
	struct mdp_slot {
		u32 count;
		u32 *data;
	} slots[512];
};

static bool mdp_stream_open_ok(const struct receiver *r)
{
	return r->armed && (r->chart || r->live);
}

static void mdp_drop_slot(struct mdp_file *f, struct mdp_slot *slot)
{
	if (!slot->data)
		return;
	kfree(slot->data);
	slot->data = NULL;
	slot->count = 0;
	f->m->live--;
	f->m->freed++;
}

static bool mdp_slot_ptr(struct mdp_file *f, u32 id, u32 **out)
{
	u32 slot = id >> 16;
	u32 word = id & 0xffff;

	if (slot >= ARRAY_SIZE(f->slots) || !f->slots[slot].data ||
	    word >= f->slots[slot].count)
		return false;
	if (out)
		*out = &f->slots[slot].data[word];
	return true;
}

static int mdp_copy_readback(struct mdp_file *f, u32 count, u64 ids_u, u64 vals_u)
{
	u32 i, id, *ptr;
	u32 __user *ids = u64_to_user_ptr(ids_u);
	u32 __user *vals = u64_to_user_ptr(vals_u);

	if (!count)
		return 0;
	if (count > 4096 || !ids || !vals)
		return -EINVAL;
	for (i = 0; i < count; ++i) {
		if (get_user(id, ids + i))
			return -EFAULT;
		if (!mdp_slot_ptr(f, id, &ptr))
			return -EINVAL;
		if (put_user(*ptr, vals + i))
			return -EFAULT;
	}
	return 0;
}

/* The ID is a slot index in the top half and a word offset below it.
 * Never return the allocation address. A slot is private to its file.
 */
static int mdp_readback_slot(struct mdp_file *f, void __user *data, bool allocate)
{
	struct mdp_discovery *m = f->m;
	struct mdp_readback req;
	struct mdp_slot *slot;
	u32 i;

	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	if (!allocate) {
		i = req.start >> 16;
		if ((req.start & 0xffff) || i >= ARRAY_SIZE(f->slots) || !f->slots[i].data)
			return -EINVAL;
		mdp_drop_slot(f, &f->slots[i]);
		return 0;
	}
	if (!req.count || req.count > 4096)
		return -EINVAL;
	if (m->live >= 1024)
		return -ENOSPC;
	for (i = 0; i < ARRAY_SIZE(f->slots); i++)
		if (!f->slots[i].data)
			break;
	if (i == ARRAY_SIZE(f->slots))
		return -ENOSPC;
	slot = &f->slots[i];
	slot->data = kcalloc(req.count, sizeof(*slot->data), GFP_KERNEL);
	if (!slot->data)
		return -ENOMEM;
	slot->count = req.count;
	m->live++;
	m->allocated++;
	if (req.count > m->max_words)
		m->max_words = req.count;
	req.start = i << 16;
	if (copy_to_user(data, &req, sizeof(req))) {
		mdp_drop_slot(f, slot);
		return -EFAULT;
	}
	return 0;
}

/* Keep only operation, engine, register offset or event, and coarse
 * value and mask categories. No addresses, pixel data, or caller masks.
 * This format cannot be replayed as a hardware command stream.
 */
static u32 mdp_describe(struct mdp_discovery *m, const struct mdp_op *op)
{
	struct cam_heap *h = m->r->heap;
	u32 tag = 0, mask = 0, engine = op->engine & 63;

	if (!op->op) {
		guard(mutex)(&h->map_lock);
		if (op->value < 8)
			tag = op->value;
		else if (cq_mapped(h, op->value))
			tag = 8;
		else if (op->value <= 65535)
			tag = 9;
		else
			tag = 10;
		mask = op->mask == U32_MAX ? 3 : !op->mask ? 0 : op->mask == 1 ? 1 : 2;
	} else if (op->op >= 3 && op->op <= 7) {
		engine = 0;
	}
	return ((u32)op->op << 28) | (engine << 22) | ((u32)op->offset << 6) |
	       (mask << 4) | tag;
}

/* Return a one-based index only when the entire range belongs to a live
 * non-firmware camera DMA-BUF. Addresses stay inside the kernel.
 */
static u32 preview_span(struct cam_heap *h, u32 base, u32 offset, u32 length)
{
	u32 i;

	if (!base || !length)
		return 0;
	for (i = 0; i < h->map_count; ++i) {
		struct cam_iova_item *e = h->map_list + i;
		u32 low = lower_32_bits(e->map.start);

		if (!e->region && base >= low &&
		    (u64)(base - low) + offset + length <= e->buf->size)
			return i + 1;
	}
	return 0;
}

static void preview_measure(struct cam_heap *h, struct preview_scan *s, const struct mdp_op *op)
{
	struct preview_bounds *b = &s->b;
	u32 n, width, height, y, c;
	u32 v = op->value;

	if (op->op)
		return;
	if ((op->engine == 36 || op->engine == 40) && op->offset == 0x208) {
		guard(mutex)(&h->map_lock);
		b->cq = !!preview_span(h, v, 0, 256);
	}
	if (op->engine < 17 || op->engine > 20)
		return;
	switch (op->offset) {
	case 0xf00: s->base = v; return;
	case 0xf04: s->chroma = v; return;
	case 0xf08: s->third = v; return;
	case 0x000: b->format = v & 31; return;
	case 0x024: s->target = v; return;
	case 0x02c: s->offset = v; return;
	case 0x038: s->c_offset = v; return;
	case 0x030: b->stride = v & 65535; return;
	case 0x03c: b->c_stride = v & 65535; return;
	case 0x07c:
		if (!(v & op->mask & 1))
			return;
		break;
	default:
		return;
	}
	n = b->tiles++;
	if (n >= ARRAY_SIZE(b->w))
		return;
	width = s->target & 0x1fff;
	height = (s->target >> 16) & 0x1fff;
	b->w[n] = width;
	b->h[n] = height;
	b->y[n] = s->offset;
	b->c[n] = s->c_offset;
	if (!width || !height || !b->stride)
		return;
	b->layout |= BIT(n);
	guard(mutex)(&h->map_lock);
	y = preview_span(h, s->base, s->offset, 1);
	c = s->chroma ? preview_span(h, s->chroma, s->c_offset, 1) : y;
	if (y && c) {
		b->checked |= BIT(n);
		b->last += width;
	}
}

/* Measure RDMA consumer geometry for diagnostics. */
static void preview_source(struct mdp_file *f, struct preview_input *b,
			   const struct mdp_op *ops, u32 count)
{
	struct cam_heap *h = f->m->r->heap;
	u32 base[2] = {}, n;

	memset(b, 0, sizeof(*b));
	guard(mutex)(&h->map_lock);
	for (n = 0; n < count; n++) {
		const struct mdp_op *op = ops + n;
		u32 value = op->value;

		if (op->op)
			continue;
		if (op->engine >= 17 && op->engine <= 20 && op->offset == 0xf00) {
			u32 pos = preview_span(h, value, 0, 1);

			b->output = !!pos;
			b->separate = pos && pos != f->last_output;
		}
		if (op->engine < 1 || op->engine > 4)
			continue;
		switch (op->offset) {
		case 0x030: b->format = value & 31; break;
		case 0x060: b->stride = value & 65535; break;
		case 0x090: b->c_stride = value & 65535; break;
		case 0xf00:
		case 0xf08: {
			u32 p = op->offset == 0xf08;
			u32 pos = preview_span(h, value, 0, 1);

			base[p] = value;
			if (pos && pos == f->last_output)
				b->linked |= BIT(p);
			break;
		}
		case 0x100:
		case 0x108: {
			u32 p = op->offset == 0x108;

			if (base[p] && value >= base[p] && value - base[p] < (64U << 20))
				b->span[p] = value - base[p];
			break;
		}
		case 0x118:
		case 0x120:
			if (b->count < 2) {
				if (op->offset == 0x118)
					b->source[b->count] = value;
				else
					b->offset[b->count] = value;
			}
			break;
		case 0x070:
			if (b->count < 2) {
				b->width[b->count] = value & 0x1fff;
				b->height[b->count] = (value >> 16) & 0x1fff;
			}
			b->count++;
			break;
		}
	}
}

static int preview_submit(struct mdp_file *f, const struct mdp_submit *s,
			  const struct mdp_op *ops, void __user *data);

#ifdef CHOPIN_MDP_GCE
static int mdp_async_wait(struct mdp_file *f, unsigned int i);
static void mdp_async_drain(struct mdp_file *f);
#endif

static int mdp_wait_done(struct mdp_file *f, void __user *data)
{
	struct mdp_wait w;
	int i, rc;

	if (copy_from_user(&w, data, sizeof(w)))
		return -EFAULT;
	if (!w.job || w.legacy)
		return -EOPNOTSUPP;
	for (i = 0; i < ARRAY_SIZE(f->completed); ++i) {
		if (f->completed[i] != w.job)
			continue;
#ifdef CHOPIN_MDP_GCE
		if (f->pending[i]) {
			rc = mdp_async_wait(f, i);
			if (rc)
				return rc;
		}
#endif
		if (w.count) {
			rc = mdp_copy_readback(f, w.count, w.ids, w.values);
			if (rc)
				return rc;
		}
		f->completed[i] = 0;
		f->m->waits++;
		return 0;
	}
	return -ENOENT;
}

extern struct mutex *chopin_codec_transition_mutex(void);

static int mdp_codec_submit(struct mdp_file *f, const struct mdp_submit *s,
			    struct mdp_op *ops, void __user *data);

/* Snapshot the job once. Validation and execution use the same immutable
 * copy, and no caller pointers or register data survive it.
 */
static int mdp_inspect(struct mdp_file *f, void __user *data)
{
	struct mdp_discovery *m = f->m;
	struct mdp_submit s;
	struct preview_scan scan = {};
	struct mdp_op *ops;
	bool has_rdma = false;
	u32 i;
	int rc = -EOPNOTSUPP;

	if (copy_from_user(&s, data, sizeof(s)))
		return -EFAULT;
	if (s.secure || !s.records || !s.count || s.count > MDP_MAX_OPS)
		return -EINVAL;
	ops = kvcalloc(s.count, sizeof(*ops), GFP_KERNEL);
	if (!ops)
		return -ENOMEM;
	if (copy_from_user(ops, u64_to_user_ptr(s.records), s.count * sizeof(*ops))) {
		rc = -EFAULT;
		goto done;
	}
	if (f->media) {
		struct mutex *(*get_lock)(void) = symbol_get(chopin_codec_transition_mutex);
		struct mutex *transition;

		if (!get_lock) {
			rc = -ENODEV;
			goto done;
		}
		transition = get_lock();
		mutex_lock(transition);
		m->submitted++;
		m->meta_count = s.count;
		m->flags = s.flags;
		rc = mdp_codec_submit(f, &s, ops, data);
		mutex_unlock(transition);
		symbol_put(chopin_codec_transition_mutex);
		goto done;
	}
	m->plan_count = 0;
	for (i = 0; i < s.count; ++i) {
		u32 op = ops[i].op, unit = ops[i].engine;

		if (op > 14 || op == 10)
			goto done;
		if (!op && unit >= 1 && unit <= 4)
			has_rdma = true;
		preview_measure(m->r->heap, &scan, &ops[i]);
		if (i < ARRAY_SIZE(m->plan))
			m->plan[i] = mdp_describe(m, &ops[i]);
		m->op_mask |= BIT(op);
		if ((op < 3 || (op >= 8 && op < 14)) && unit < 64)
			m->units |= BIT_ULL(unit);
	}
	m->bounds = scan.b;
	m->flags = s.flags;
	m->plan_count = min_t(u32, s.count, ARRAY_SIZE(m->plan));
	m->meta_count = s.count;
	m->submitted++;
	m->read_count = s.reads;
	m->extension = !!s.extension;
	if (has_rdma)
		preview_source(f, &m->input, ops, s.count);
	if (m->r->execute) {
		rc = preview_submit(f, &s, ops, data);
		if (rc) {
			u32 idx = m->bad_step && m->bad_step <= s.count ? m->bad_step - 1 : 0;

			m->rej_rc = rc;
			m->rej_step = m->bad_step;
			m->rej_count = s.count;
			m->rej_reads = s.reads;
			m->rej_flags = s.flags;
			m->rej_op = ops[idx].op;
			m->rej_eng = ops[idx].engine;
			m->rej_off = ops[idx].offset;
			m->rej_val = ops[idx].value;
			m->rej_mask = ops[idx].mask;
			dev_warn_ratelimited(m->r->cam->dev,
					     "mdp reject rc=%d count=%u flags=%llx reads=%u ext=%u step=%u op=%u eng=%u off=%#x val=%#x mask=%#x\n",
					     rc, s.count, s.flags, s.reads, !!s.extension,
					     m->bad_step, m->rej_op, m->rej_eng, m->rej_off,
					     m->rej_val, m->rej_mask);
		}
		if (!rc && scan.base) {
			struct cam_heap *h = m->r->heap;

			guard(mutex)(&h->map_lock);
			f->last_output = preview_span(h, scan.base, 0, 1);
			f->produced[f->next++ % ARRAY_SIZE(f->produced)] = scan.base;
		}
	}
done:
	kvfree_sensitive(ops, s.count * sizeof(*ops));
	return rc;
}

static bool mdp_media_uid(void)
{
	return uid_eq(current_euid(), KUIDT_INIT(1046));
}

static int mdp_info_open(struct inode *inode, struct file *file)
{
	struct mdp_discovery *m = container_of(file->private_data, struct mdp_discovery, misc);
	struct mdp_file *f;
	u32 display_sid = mdp_display_sid();
	bool media = mdp_media_uid() || display_sid;

	if (!camera_uid() && !media && !capable(CAP_SYS_ADMIN))
		return -EACCES;
	guard(mutex)(&m->r->cam->lock);
	if (media && m->r->cam->pm_suspended_live) {
		int ret = cam_pm_restore_locked(m->r->cam);

		if (ret)
			return ret;
	}
	if (!mdp_stream_open_ok(m->r) && !capable(CAP_SYS_ADMIN))
		return -EHOSTDOWN;
	if (m->users >= 64)
		return -EMFILE;
	f = kzalloc(sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;
	/* Display shares only the FD-validated media path. */
	f->media = media;
	f->display_sid = display_sid;
	f->m = m;
	m->users++;
	if (f->media)
		m->media_users++;
	m->opens++;
	file->private_data = f;
	return 0;
}

static int mdp_info_release(struct inode *inode, struct file *file)
{
	struct mdp_file *f = file->private_data;
	struct mdp_discovery *m = f->m;
	u32 i;

	guard(mutex)(&m->r->cam->lock);
#ifdef CHOPIN_MDP_GCE
	mdp_async_drain(f);
#endif
	for (i = 0; i < ARRAY_SIZE(f->slots); ++i)
		mdp_drop_slot(f, &f->slots[i]);
	m->users--;
	if (f->media)
		m->media_users--;
	kfree(f);
	return 0;
}

static long mdp_info_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct mdp_file *f = file->private_data;
	struct mdp_discovery *m = f->m;
	void __user *data = (void __user *)arg;
	unsigned int nr = _IOC_NR(cmd);
	int rc;

	if (f->display_sid) {
		u32 sid;

		security_cred_getsecid(current_cred(), &sid);
		if (!uid_eq(current_euid(), KUIDT_INIT(1000)) || sid != f->display_sid)
			return -EACCES;
	} else if (f->media ? !mdp_media_uid() : (!camera_uid() && !capable(CAP_SYS_ADMIN))) {
		return -EACCES;
	}
	if (_IOC_TYPE(cmd) != 'x')
		return -ENOTTY;
	guard(mutex)(&m->r->cam->lock);
	if (nr < 64)
		m->requests |= BIT_ULL(nr);
	if (nr == 20)
		m->job_size = _IOC_SIZE(cmd);
	switch (cmd) {
	case MDP_RB_ALLOC:
	case MDP_RB_FREE:
		if (!f->media && (!camera_uid() || !mdp_stream_open_ok(m->r)))
			return -EACCES;
		rc = mdp_readback_slot(f, data, cmd == MDP_RB_ALLOC);
		if (rc)
			m->failures++;
		return rc;
	case MDP_RB_READ: {
		struct mdp_read_readback req;

		if (!f->media && (!camera_uid() || !mdp_stream_open_ok(m->r)))
			return -EACCES;
		if (copy_from_user(&req, data, sizeof(req)))
			return -EFAULT;
		return mdp_copy_readback(f, req.count, req.ids, req.values);
	}
	case MDP_SUBMIT:
		/* The media HAL keeps its file across suspend. This path owns
		 * cam->lock until synchronous completion and all DMA teardown.
		 */
		if (f->media && m->r->cam->pm_suspended_live) {
			rc = cam_pm_restore_locked(m->r->cam);
			if (rc)
				return rc;
		}
		if ((!f->media && !camera_uid()) || !mdp_stream_open_ok(m->r))
			return -EACCES;
		rc = mdp_inspect(f, data);
		if (rc)
			m->rejected++;
		m->status = rc;
		return rc;
	case MDP_WAIT:
		if (!f->media && (!camera_uid() || !m->r->armed || !m->r->execute))
			return -EACCES;
		return mdp_wait_done(f, data);
	case MDP_GET_CAPS:
		/* This bit describes WFE support on the GCE hardware. */
		if (put_user((u32)MDP_CAP_WFE, (u32 __user *)data))
			return -EFAULT;
		m->caps++;
		return 0;
	case MDP_GET_DATA:
		if (copy_to_user(data, &chopin_gce_data, sizeof(chopin_gce_data)))
			return -EFAULT;
		m->reads++;
		return 0;
	default:
		m->denied++;
		m->last = nr;
		return -ENOTTY;
	}
}

static const struct file_operations mdp_info_ops = {
	.owner = THIS_MODULE, .open = mdp_info_open, .release = mdp_info_release,
	.unlocked_ioctl = mdp_info_ioctl,
};

static ssize_t mdp_plan_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cam *cam = dev_get_drvdata(dev);
	struct receiver *r = cam->receiver;
	struct mdp_discovery *m;
	u32 i;
	int n = 0;

	guard(mutex)(&cam->lock);
	if (!r || !r->discovery)
		return -ENODEV;
	m = r->discovery;
	for (i = 0; i < m->plan_count; ++i)
		n += sysfs_emit_at(buf, n, "%08x\n", m->plan[i]);
	return n;
}

static struct device_attribute dev_attr_mdp_plan =
	__ATTR(mdp_plan, 0400, mdp_plan_show, NULL);

static ssize_t mdp_input_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cam *cam = dev_get_drvdata(dev);
	struct receiver *r = cam->receiver;
	struct preview_input *p;

	guard(mutex)(&cam->lock);
	if (!r || !r->discovery)
		return -ENODEV;
	p = &r->discovery->input;
	return sysfs_emit(buf, "mdp_input=%u format=%u stride=%u,%u span=%u,%u y=%u,%u c=%u,%u w=%u,%u h=%u,%u linked=%u output=%u separate=%u\n",
			  p->count, p->format, p->stride, p->c_stride, p->span[0], p->span[1],
			  p->source[0], p->source[1], p->offset[0], p->offset[1], p->width[0],
			  p->width[1], p->height[0], p->height[1], p->linked, p->output, p->separate);
}

static struct device_attribute dev_attr_mdp_input =
	__ATTR(mdp_input, 0400, mdp_input_show, NULL);

static int mdp_info_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct mdp_discovery *m;
	int rc;

	BUILD_BUG_ON(sizeof(struct mdp_info) != 6032);
	BUILD_BUG_ON(sizeof(struct mdp_submit) != 336);
	BUILD_BUG_ON(sizeof(struct mdp_wait) != 48);
	BUILD_BUG_ON(sizeof(struct mdp_op) != 16);
	BUILD_BUG_ON(sizeof(struct mdp_read_readback) != 24);
	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->r = r;
	r->discovery = m;
	m->misc = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "mtk_mdp",
		.fops = &mdp_info_ops, .parent = dev, .mode = 0600 };
	rc = misc_register(&m->misc);
	if (rc)
		return rc;
	return devm_add_action_or_reset(dev, receiver_drop, &m->misc);
}

static int mdp_info_stats(struct receiver *r, char *buf, int n)
{
	struct mdp_discovery *m = r->discovery;
	struct preview_bounds *b;
	int written;

	if (!m)
		return 0;
	b = &m->bounds;
	written = sysfs_emit_at(buf, n, "mdp_info=%u users=%u caps=%u reads=%u requests=%llx denied=%u last=%u\n"
			     "mdp_slots=%u freed=%u live=%u max_words=%u errors=%u\n"
			     "mdp_jobs=%u size=%u records=%u ops=%x engines=%llx flags=%llx rejected=%u\n",
			     m->opens, m->users, m->caps, m->reads, m->requests, m->denied, m->last,
			     m->allocated, m->freed, m->live, m->max_words, m->failures,
			     m->submitted, m->job_size, m->meta_count, m->op_mask, m->units,
			     m->flags, m->rejected);
	return written + sysfs_emit_at(buf, n + written,
			"mdp_tiles=%u format=%u stride=%u,%u widths=%u,%u,%u heights=%u,%u,%u y=%u,%u,%u c=%u,%u,%u layout=%u checked=%u end=%u cq=%u\n"
			"mdp_reject rc=%d count=%u flags=%llx reads=%u step=%u op=%u eng=%u off=%#x val=%#x mask=%#x\n",
			b->tiles, b->format, b->stride, b->c_stride, b->w[0], b->w[1], b->w[2],
			b->h[0], b->h[1], b->h[2], b->y[0], b->y[1], b->y[2],
			b->c[0], b->c[1], b->c[2], b->layout, b->checked, b->last, b->cq,
			m->rej_rc, m->rej_count, m->rej_flags, m->rej_reads, m->rej_step,
			m->rej_op, m->rej_eng, m->rej_off, m->rej_val, m->rej_mask);
}
#endif
