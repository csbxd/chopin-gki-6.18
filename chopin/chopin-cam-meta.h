/* SPDX-License-Identifier: GPL-2.0-only */
/* The camera service uses gralloc-extra's 64 byte SF metadata record.
 * The paired linear allocator transports two descriptors of one DMA-BUF.
 * Associate the otherwise opaque record with that object, never its fd
 * number or contents. Scope it to the client's GED bridge lifetime.
 */
#ifndef CHOPIN_CAM_META_H
#define CHOPIN_CAM_META_H
#include <linux/proc_fs.h>

struct cam_ge_package {
	u32 id, size;
	u64 input;
	u32 in_bytes, reserved;
	u64 output;
	u32 out_bytes, pad;
};
struct cam_ge_query {
	s32 fd;
	u32 region, offset, count;
};
struct cam_ge_reply {
	s32 status;
	u32 values[16];
};
struct cam_ge_record {
	struct dma_buf *buf;
	u32 values[16];
};
struct cam_ge_client {
	struct receiver *r;
	struct mutex lock;
	struct cam_ge_record records[128];
	size_t bytes;
	u32 count;
};

#define CAM_GE_READ	_IOWR('g', 101, struct cam_ge_package)
#define CAM_GE_WRITE	_IOWR('g', 102, struct cam_ge_package)

static bool cam_ge_in_heap(struct receiver *r, const struct dma_buf *buf)
{
	struct cam_heap *h;
	u32 i;

	if (!r || !r->heap)
		return false;
	h = r->heap;
	guard(mutex)(&h->map_lock);
	for (i = 0; i < h->map_count; ++i)
		if (!h->map_list[i].region && h->map_list[i].buf == buf)
			return true;
	return false;
}

static void cam_ge_reclaim_locked(struct cam_ge_client *c)
{
	u32 i = 0;

	while (i < c->count) {
		struct dma_buf *old = c->records[i].buf;
		long refs = (old && old->file) ? file_count(old->file) : 0;

		if (refs == 1 || (refs == 2 && (!c->r || READ_ONCE(c->r->ge_users) <= 1) &&
				  cam_ge_in_heap(c->r, old))) {
			c->bytes -= old->size;
			dma_buf_put(old);
			c->count--;
			if (i < c->count)
				c->records[i] = c->records[c->count];
			memset(&c->records[c->count], 0, sizeof(c->records[0]));
		} else {
			i++;
		}
	}
}

static int cam_ge_access(struct cam_ge_client *c, unsigned int cmd,
			 const struct cam_ge_package *p)
{
	void __user *in = u64_to_user_ptr(p->input);
	void __user *out = u64_to_user_ptr(p->output);
	struct cam_ge_query q;
	struct cam_ge_reply reply = {};
	struct dma_buf *buf;
	bool write = cmd == CAM_GE_WRITE;
	u32 i, values[16];
	int rc = 0;

	if (!write && cmd != CAM_GE_READ)
		return -ENOTTY;
	if (p->id != cmd || p->size != sizeof(*p) ||
	    p->in_bytes != sizeof(q) + (write ? sizeof(values) : 0) ||
	    p->out_bytes != (write ? sizeof(reply.status) : sizeof(reply)))
		return -EINVAL;
	if (copy_from_user(&q, in, sizeof(q)))
		return -EFAULT;
	if (q.fd < 0 || q.region != 2 || q.offset || q.count != ARRAY_SIZE(values))
		return -EINVAL;
	if (write && copy_from_user(values, in + sizeof(q), sizeof(values)))
		return -EFAULT;
	buf = dma_buf_get(q.fd);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	if (!buf->size || buf->size > SZ_64M || !buf->exp_name ||
	    (strcmp(buf->exp_name, "system") && strcmp(buf->exp_name, "system-uncached"))) {
		dma_buf_put(buf);
		return -EOPNOTSUPP;
	}
	scoped_guard(mutex, &c->lock) {
		if (write)
			cam_ge_reclaim_locked(c);
		for (i = 0; i < c->count; ++i)
			if (c->records[i].buf == buf)
				break;
		if (!write) {
			if (i < c->count)
				memcpy(reply.values, c->records[i].values, sizeof(values));
		} else if (i == c->count && (i == ARRAY_SIZE(c->records) ||
					     buf->size > SZ_256M - c->bytes)) {
			rc = -ENOSPC;
		} else {
			if (i == c->count) {
				get_dma_buf(buf);
				c->records[i].buf = buf;
				c->bytes += buf->size;
				c->count++;
			}
			memcpy(c->records[i].values, values, sizeof(values));
		}
	}
	dma_buf_put(buf);
	if (rc)
		return rc;
	return copy_to_user(out, &reply, p->out_bytes) ? -EFAULT : 0;
}

static int cam_ge_open(struct inode *inode, struct file *file)
{
	struct receiver *r = pde_data(inode);
	struct cam_ge_client *c;

	if (!camera_uid() && !capable(CAP_SYS_ADMIN))
		return -EACCES;
	guard(mutex)(&r->cam->lock);
	if ((!r->armed || (!r->chart && !r->live)) && !capable(CAP_SYS_ADMIN))
		return -EHOSTDOWN;
	if (r->ge_users >= 4)
		return -EMFILE;
	c = kzalloc(sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	c->r = r;
	mutex_init(&c->lock);
	r->ge_users++;
	r->ge_opens++;
	file->private_data = c;
	return 0;
}

static long cam_ge_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct cam_ge_client *c = file->private_data;
	struct receiver *r = c->r;
	struct cam_ge_package p;
	int rc;

	if (!camera_uid() && !capable(CAP_SYS_ADMIN))
		return -EACCES;
	if (cmd != CAM_GE_READ && cmd != CAM_GE_WRITE)
		return -ENOTTY;
	if (copy_from_user(&p, (void __user *)arg, sizeof(p)))
		return -EFAULT;
	rc = cam_ge_access(c, cmd, &p);
	guard(mutex)(&r->cam->lock);
	if (rc) {
		r->ge_fail++;
		r->ge_last = rc;
	} else if (cmd == CAM_GE_WRITE) {
		r->ge_writes++;
	} else {
		r->ge_reads++;
	}
	return rc;
}

static int cam_ge_release(struct inode *inode, struct file *file)
{
	struct cam_ge_client *c = file->private_data;
	struct receiver *r = c->r;

	while (c->count)
		dma_buf_put(c->records[--c->count].buf);
	kfree_sensitive(c);
	guard(mutex)(&r->cam->lock);
	r->ge_users--;
	return 0;
}

static const struct proc_ops cam_ge_ops = {
	.proc_open = cam_ge_open, .proc_ioctl = cam_ge_ioctl, .proc_release = cam_ge_release,
};

static void cam_ge_drop(void *data)
{
	proc_remove(data);
}

static int cam_ge_setup(struct receiver *r)
{
	struct proc_dir_entry *entry;

	BUILD_BUG_ON(sizeof(struct cam_ge_package) != 40);
	BUILD_BUG_ON(sizeof(struct cam_ge_query) != 16);
	BUILD_BUG_ON(sizeof(struct cam_ge_reply) != 68);
#ifdef CHOPIN_MALI_GED
	/* Full MTK GED bridge (/proc/ged) is owned by chopin_mali.ko (supports
	 * Arm Mali r32p1 libged.so / libgralloc_extra.so AND camera DMA-BUF).
	 * Skipping proc_create_data("ged") here avoids a duplicate-proc WARN_ON.
	 */
	(void)entry;
	(void)cam_ge_ops;
	(void)cam_ge_drop;
	return 0;
#else
	entry = proc_create_data("ged", 0666, NULL, &cam_ge_ops, r);
	if (!entry)
		return 0;
	proc_set_user(entry, KUIDT_INIT(1047), KGIDT_INIT(1047));
	return devm_add_action_or_reset(r->cam->dev, cam_ge_drop, entry);
#endif
}
#endif
