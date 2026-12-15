/* SPDX-License-Identifier: GPL-2.0-only */
/* MT6893 MDP discovery and per-file readback storage. No raw commands,
 * register access, address lookup, execution or synthetic completions.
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
struct mdp_readback {
	u32 count, start;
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

struct mdp_discovery {
	struct miscdevice misc;
	struct receiver *r;
	u32 opens, users, caps, reads, denied, last;
	u64 requests;
	u32 allocated, freed, live, max_words, failures;
	u32 submitted, meta_count, op_mask, rejected, job_size;
	u64 units, flags;
	u32 plan[448], plan_count;
};

struct mdp_file {
	struct mdp_discovery *m;
	struct mdp_slot {
		u32 count;
		u32 *data;
	} slots[256];
};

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
	if (m->live >= 512)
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
	} else if (op->op == 3 || op->op == 5) {
		engine = 0;
	}
	return ((u32)op->op << 28) | (engine << 22) | ((u32)op->offset << 6) |
	       (mask << 4) | tag;
}

/* Classify the paired HAL's workload without saving its input, accepting
 * secure requests, or issuing any operations. No job ID is produced.
 */
static int mdp_inspect(struct mdp_discovery *m, void __user *data)
{
	struct mdp_submit s;
	struct mdp_op ops[32];
	struct mdp_op __user *src;
	u32 pos, i, count;

	if (copy_from_user(&s, data, sizeof(s)))
		return -EFAULT;
	if (s.secure || !s.records || !s.count || s.count > 32768)
		return -EINVAL;
	src = u64_to_user_ptr(s.records);
	m->plan_count = 0;
	for (pos = 0; pos < s.count; pos += count) {
		count = min_t(u32, s.count - pos, ARRAY_SIZE(ops));
		if (copy_from_user(ops, src + pos, count * sizeof(*ops)))
			return -EFAULT;
		for (i = 0; i < count; ++i) {
			u32 op = ops[i].op, unit = ops[i].engine;

			if (op > 14 || op == 10)
				return -EOPNOTSUPP;
			if (pos + i < ARRAY_SIZE(m->plan))
				m->plan[pos + i] = mdp_describe(m, &ops[i]);
			m->op_mask |= BIT(op);
			if ((op < 3 || (op >= 8 && op < 14)) && unit < 64)
				m->units |= BIT_ULL(unit);
		}
	}
	m->flags |= s.flags;
	m->plan_count = min_t(u32, s.count, ARRAY_SIZE(m->plan));
	m->meta_count = s.count;
	m->submitted++;
	return -EOPNOTSUPP;
}

static int mdp_info_open(struct inode *inode, struct file *file)
{
	struct mdp_discovery *m = container_of(file->private_data, struct mdp_discovery, misc);
	struct mdp_file *f;

	if (!camera_uid() && !capable(CAP_SYS_ADMIN))
		return -EACCES;
	guard(mutex)(&m->r->cam->lock);
	if ((!m->r->armed || !m->r->chart) && !capable(CAP_SYS_ADMIN))
		return -EHOSTDOWN;
	if (m->users >= 64)
		return -EMFILE;
	f = kzalloc(sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;
	f->m = m;
	m->users++;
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
	for (i = 0; i < ARRAY_SIZE(f->slots); ++i)
		mdp_drop_slot(f, &f->slots[i]);
	m->users--;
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

	if (!camera_uid() && !capable(CAP_SYS_ADMIN))
		return -EACCES;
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
		if (!camera_uid() || !m->r->armed || !m->r->chart)
			return -EACCES;
		rc = mdp_readback_slot(f, data, cmd == MDP_RB_ALLOC);
		if (rc)
			m->failures++;
		return rc;
	case MDP_SUBMIT:
		if (!camera_uid() || !m->r->armed || !m->r->chart)
			return -EACCES;
		m->rejected++;
		return mdp_inspect(m, data);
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

static int mdp_info_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct mdp_discovery *m;
	int rc;

	BUILD_BUG_ON(sizeof(struct mdp_info) != 6032);
	BUILD_BUG_ON(sizeof(struct mdp_submit) != 336);
	BUILD_BUG_ON(sizeof(struct mdp_op) != 16);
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

	if (!m)
		return 0;
	return sysfs_emit_at(buf, n, "mdp_info=%u users=%u caps=%u reads=%u requests=%llx denied=%u last=%u\n"
			     "mdp_slots=%u freed=%u live=%u max_words=%u errors=%u\n"
			     "mdp_jobs=%u size=%u records=%u ops=%x engines=%llx flags=%llx rejected=%u\n",
			     m->opens, m->users, m->caps, m->reads, m->requests, m->denied, m->last,
			     m->allocated, m->freed, m->live, m->max_words, m->failures,
			     m->submitted, m->job_size, m->meta_count, m->op_mask, m->units,
			     m->flags, m->rejected);
}
#endif
