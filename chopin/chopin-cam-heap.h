/* SPDX-License-Identifier: GPL-2.0-only */
/* Legacy 64-bit ION allocation ABI for the paired camera service.
 * The backing store is always an actual system DMA-BUF. There is no
 * direct physical address interface or protected heap emulation.
 */
#ifndef CHOPIN_CAM_HEAP_H
#define CHOPIN_CAM_HEAP_H
#include <linux/compat.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/file.h>
#include <linux/idr.h>
#include <linux/sizes.h>

MODULE_IMPORT_NS("DMA_BUF");

struct cam_ion_alloc {
	u64 length, align;
	u32 heaps, flags;
	s32 handle;
	u32 pad;
};
struct compat_cam_ion_alloc {
	u32 length, align, heaps, flags;
	s32 handle;
};
struct cam_ion_fd {
	s32 handle, fd;
};
struct cam_ion_custom {
	u32 type, pad;
	u64 data;
};
struct compat_cam_ion_custom {
	u32 type;
	u32 data;
};
/* Stock MTK compat_ion.c puts compat_u64 (8-byte aligned on arm64) inside both
 * compat_ion_sys_data and compat_ion_mm_data unions, so each union starts at
 * offset 8 immediately after the 4-byte command field.
 */
struct compat_cam_ion_name {
	u32 code, pad;
	char name[48];
};
struct compat_cam_ion_label {
	u32 code, pad;
	s32 handle;
	char name[48];
	u32 values[4];
};
struct compat_cam_cache_range {
	u32 code, pad;
	s32 handle;
	u32 address;
	u32 length;
	u32 op;
	u64 iova;
};
static_assert(offsetof(struct compat_cam_ion_name, name) == 8);
static_assert(offsetof(struct compat_cam_ion_label, handle) == 8);
static_assert(offsetof(struct compat_cam_ion_label, name) == 12);
static_assert(offsetof(struct compat_cam_ion_label, values) == 60);
static_assert(offsetof(struct compat_cam_cache_range, handle) == 8);
static_assert(offsetof(struct compat_cam_cache_range, address) == 12);
static_assert(offsetof(struct compat_cam_cache_range, length) == 16);
static_assert(offsetof(struct compat_cam_cache_range, op) == 20);
static_assert(offsetof(struct compat_cam_cache_range, iova) == 24);
static_assert(sizeof(struct compat_cam_cache_range) == 32);
struct cam_ion_heap {
	char name[32];
	u32 type, id, reserved[3];
};
struct cam_ion_query {
	u32 count, pad;
	u64 heaps;
	u32 reserved[2];
};
struct cam_ion_name {
	u32 code, pad;
	char name[48];
};
struct cam_ion_label {
	u32 code, pad;
	s32 handle;
	u32 reserved;
	char name[48];
	u32 values[4];
};
struct cam_ion_handle {
	struct camera_mapping codec, post;
	struct dma_buf *buf;
	struct cam_ion_label label;
	unsigned int refs;
	bool local;
};
struct cam_cache_range {
	u32 code, pad;
	s32 handle;
	u32 unused;
	u64 address;
	u32 length, op;
	u64 iova;
};
#define CI_ALLOC	_IOWR('I', 0, struct cam_ion_alloc)
#define CI_FREE		_IOWR('I', 1, s32)
#define CI_MAP		_IOWR('I', 2, struct cam_ion_fd)
#define CI_SHARE	_IOWR('I', 4, struct cam_ion_fd)
#define CI_IMPORT	_IOWR('I', 5, struct cam_ion_fd)
#define CI_CUSTOM	_IOWR('I', 6, struct cam_ion_custom)
#define CI_SYNC		_IOWR('I', 7, struct cam_ion_fd)
#define CI_QUERY	_IOWR('I', 8, struct cam_ion_query)
#define COMPAT_CI_ALLOC		_IOWR('I', 0, struct compat_cam_ion_alloc)
#define COMPAT_CI_CUSTOM	_IOWR('I', 6, struct compat_cam_ion_custom)
#define CAM_IOVA_LIMIT	1024
/* The ISP and app streams share the session, but have separate ion
 * clients. The mapping budget covers their union, including imports.
 */
#define CAM_IOVA_BYTES	(6UL * SZ_128M)

struct cam_heap {
	struct miscdevice dev;
	bool online;
	atomic_t opens, clients, active, allocs, imports, shares, syncs;
	atomic_t failures, system_ops, mm_ops, bad_op, error, flags, mask;
	atomic_t named, labeled, probes, last_port, rejected_port, rejected_sub;
	struct mutex map_lock;
	struct cam_mdp *mdp;
	struct cam_iova_item *map_list;
	u32 map_count;
	size_t map_bytes;
	u32 peak_count, map_denials;
	size_t peak_bytes;
	atomic_t iovas;
	atomic_t post_iovas, ccu_iovas;
	atomic_t raw_iovas, rejected_flags, first_rejection;
};
struct cam_heap_client {
	struct cam_heap *heap;
	struct mutex lock;
	struct idr handles;
	size_t bytes, local_bytes;
	char name[48];
};

static const struct cam_ion_heap cam_heaps[] = {
	{ .name = "ion_mm_heap_for_camera", .id = 12, .type = 12 },
	{ .name = "ion_mm_heap", .id = 10, .type = 10 },
	{ .name = "ion_system_heap", .id = 0, .type = 0 },
};

static int cam_heap_query(void __user *arg)
{
	struct cam_ion_query q;

	if (copy_from_user(&q, arg, sizeof(q)))
		return -EFAULT;
	if (q.pad || q.reserved[0] || q.reserved[1])
		return -EINVAL;
	if (!q.heaps) {
		q.count = ARRAY_SIZE(cam_heaps);
	} else {
		if (!q.count)
			return -EINVAL;
		q.count = min_t(u32, q.count, ARRAY_SIZE(cam_heaps));
		if (copy_to_user(u64_to_user_ptr(q.heaps), cam_heaps, q.count * sizeof(cam_heaps[0])))
			return -EFAULT;
	}
	return copy_to_user(arg, &q, sizeof(q)) ? -EFAULT : 0;
}

static int cam_heap_open(struct inode *inode, struct file *file)
{
	struct cam_heap *h = container_of(file->private_data, struct cam_heap, dev);
	struct cam_heap_client *c;

	if (!READ_ONCE(h->online))
		return -ENODEV;
	c = kzalloc(sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	c->heap = h;
	mutex_init(&c->lock);
	idr_init(&c->handles);
	file->private_data = c;
	atomic_inc(&h->opens);
	atomic_inc(&h->clients);
	return 0;
}

static int cam_heap_free(struct cam_heap_client *c, int id)
{
	struct cam_ion_handle *ref;

	if (id < 1)
		return -EINVAL;
	ref = idr_find(&c->handles, id);
	if (!ref)
		return -EINVAL;
	if (--ref->refs)
		return 0;
	idr_remove(&c->handles, id);
	c->bytes -= ref->buf->size;
	if (ref->local)
		c->local_bytes -= ref->buf->size;
	if (ref->post.attachment) {
		struct device *dev = ref->post.attachment->dev;

		mdp_unmap_buf(&ref->post);
		put_device(dev);
	}
	if (ref->codec.attachment) {
		struct device *dev = ref->codec.attachment->dev;

		mdp_unmap_buf(&ref->codec);
		put_device(dev);
	}
	dma_buf_put(ref->buf);
	kfree_sensitive(ref);
	atomic_dec(&c->heap->active);
	return 0;
}

static int cam_heap_close(struct inode *inode, struct file *file)
{
	struct cam_heap_client *c = file->private_data;
	struct cam_ion_handle *ref;
	int id = 0;

	while ((ref = idr_get_next(&c->handles, &id))) {
		ref->refs = 1;
		cam_heap_free(c, id);
	}
	idr_destroy(&c->handles);
	atomic_dec(&c->heap->clients);
	kfree(c);
	return 0;
}

/* Take ownership of a single dma_buf reference, including on failure. */
static int cam_heap_take(struct cam_heap_client *c, struct dma_buf *buf, bool local)
{
	struct cam_ion_handle *ref;
	int id;

	if (IS_ERR(buf))
		return PTR_ERR(buf);
	if (!local) {
		id = 0;
		while ((ref = idr_get_next(&c->handles, &id))) {
			if (ref->buf == buf) {
				dma_buf_put(buf);
				if (ref->refs == U32_MAX)
					return -EOVERFLOW;
				ref->refs++;
				return id;
			}
			id++;
		}
	}
	if (buf->size > SZ_4G - c->bytes ||
	    (local && buf->size > SZ_2G - c->local_bytes)) {
		dma_buf_put(buf);
		return -ENOMEM;
	}
	ref = kzalloc(sizeof(*ref), GFP_KERNEL);
	if (!ref) {
		dma_buf_put(buf);
		return -ENOMEM;
	}
	ref->buf = buf;
	ref->local = local;
	ref->refs = 1;
	id = idr_alloc(&c->handles, ref, 1, 16384, GFP_KERNEL);
	if (id < 0) {
		dma_buf_put(buf);
		kfree(ref);
		return id;
	}
	c->bytes += buf->size;
	if (local)
		c->local_bytes += buf->size;
	atomic_inc(&c->heap->active);
	return id;
}

static int cam_heap_alloc_core(struct cam_heap_client *c, struct cam_ion_alloc *a)
{
	struct dma_heap *heap;
	struct dma_buf *buf;
	size_t local_cap = SZ_2G;
	u32 allowed_heaps = BIT(0) | BIT(10) | BIT(12);
	int id;

	atomic_set(&c->heap->mask, a->heaps);
	atomic_set(&c->heap->flags, a->flags);
	if (!a->length || a->length > SZ_256M || a->length > local_cap - c->local_bytes ||
	    a->align > SZ_2M || (a->align && !is_power_of_2(a->align)))
		return -EINVAL;
	/* Android C2AllocatorIon probes/allocates with U32_MAX mask and BIT(16) cache hint. */
	if (a->heaps == U32_MAX)
		a->heaps = BIT(0);
	if (!a->heaps || (a->heaps & ~allowed_heaps))
		return -EOPNOTSUPP;
	heap = dma_heap_find(a->flags & 1 ? "system" : "system-uncached");
	if (!heap)
		return -ENODEV;
	buf = dma_heap_buffer_alloc(heap, a->length, O_RDWR | O_CLOEXEC, 0);
	dma_heap_put(heap);
	id = cam_heap_take(c, buf, true);
	if (id < 0)
		return id;
	a->handle = id;
	atomic_inc(&c->heap->allocs);
	return 0;
}

static int cam_heap_alloc(struct cam_heap_client *c, void __user *arg)
{
	struct cam_ion_alloc a;
	int rc;

	if (copy_from_user(&a, arg, sizeof(a)))
		return -EFAULT;
	rc = cam_heap_alloc_core(c, &a);
	if (rc)
		return rc;
	if (copy_to_user(arg, &a, sizeof(a))) {
		cam_heap_free(c, a.handle);
		return -EFAULT;
	}
	return 0;
}

static int cam_heap_fd(struct cam_heap_client *c, unsigned int op, void __user *arg)
{
	struct cam_ion_fd req;
	struct dma_buf *buf;
	struct cam_ion_handle *ref;
	int rc, fd;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (op == CI_IMPORT || op == CI_SYNC) {
		buf = dma_buf_get(req.fd);
		if (IS_ERR(buf))
			return PTR_ERR(buf);
		if (!buf->exp_name || (strcmp(buf->exp_name, "system") &&
		    strcmp(buf->exp_name, "system-uncached") &&
		    strcmp(buf->exp_name, "mtk_mm") &&
		    strcmp(buf->exp_name, "mtk_mm-uncached"))) {
			dma_buf_put(buf);
			return -EOPNOTSUPP;
		}
		if (op == CI_SYNC) {
			rc = dma_buf_end_cpu_access(buf, DMA_BIDIRECTIONAL);
			dma_buf_put(buf);
			if (!rc)
				atomic_inc(&c->heap->syncs);
			return rc;
		}
		rc = cam_heap_take(c, buf, false);
		if (rc < 0)
			return rc;
		req.handle = rc;
		if (copy_to_user(arg, &req, sizeof(req))) {
			cam_heap_free(c, rc);
			return -EFAULT;
		}
		atomic_inc(&c->heap->imports);
		return 0;
	}
	ref = idr_find(&c->handles, req.handle);
	if (!ref || req.handle <= 0)
		return -EINVAL;
	buf = ref->buf;
	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0)
		return fd;
	req.fd = fd;
	if (copy_to_user(arg, &req, sizeof(req))) {
		put_unused_fd(fd);
		return -EFAULT;
	}
	get_dma_buf(buf);
	fd_install(fd, buf->file);
	atomic_inc(&c->heap->shares);
	return 0;
}

#include "chopin-cam-iova.h"

/* The legacy library supplies a VA or IOVA range in its process.
 * Resolve only its owned handle and synchronize the full backing
 * DMA-BUF. Supplied addresses are never followed in the kernel.
 */
/* Stock ION permits size 0 for ordinary clean, invalidate, and
 * flush-by-range requests. Synchronize the owned DMA-BUF in full.
 */
static bool cam_cache_valid(const struct cam_ion_handle *ref, u32 op, u32 length)
{
	return ref && (op >= 6 || ((length || op <= 2) && length <= ref->buf->size));
}

static int cam_cache_sync(struct cam_heap_client *c, void __user *data)
{
	struct cam_cache_range req;
	struct cam_ion_handle *ref;
	int rc;

	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	if (req.code || req.op > 8 || req.handle <= 0)
		return -EINVAL;
	ref = idr_find(&c->handles, req.handle);
	if (!cam_cache_valid(ref, req.op, req.length))
		return -EINVAL;
	rc = dma_buf_begin_cpu_access(ref->buf, DMA_BIDIRECTIONAL);
	if (!rc)
		rc = dma_buf_end_cpu_access(ref->buf, DMA_BIDIRECTIONAL);
	if (!rc)
		atomic_inc(&c->heap->syncs);
	return rc;
}

/* Only handle-scoped debug attributes are retained. Values and names
 * are opaque to the driver and never included in logs or sysfs.
 */
static int cam_heap_info(struct cam_heap_client *c, u32 type, u32 sub, void __user *data)
{
	struct cam_ion_handle *ref;
	struct cam_ion_label label;

	if (!type && !sub)
		return cam_cache_sync(c, data);
	if (type == 0 && sub == 4) {
		struct cam_ion_name client;

		if (copy_from_user(&client, data, sizeof(client)))
			return -EFAULT;
		if (client.code != sub)
			return -EINVAL;
		memcpy(c->name, client.name, sizeof(c->name));
		c->name[sizeof(c->name) - 1] = 0;
		atomic_inc(&c->heap->named);
		return 0;
	}
	if (type == 1 && (sub == 0 || sub == 5 || sub == 8 || sub == 9)) {
		s32 port;
		int rc;

		if (get_user(port, (s32 __user *)data + 4))
			return -EFAULT;
		atomic_set(&c->heap->last_port, port);
		if (sub == 0 || sub == 5)
			return 0;
		if (!camera_uid() && !vcodec_uid() && !mdp_display_sid())
			return -EACCES;
		rc = sub == 8 ? cam_heap_iova(c, data) : -EOPNOTSUPP;
		if (rc) {
			atomic_cmpxchg(&c->heap->first_rejection, 0,
				       port >= 0 && port <= 736 ? port + 1 : -1);
			atomic_set(&c->heap->rejected_port, port >= 0 && port <= 736 ? port : -1);
			atomic_set(&c->heap->rejected_sub, sub);
		}
		return rc;
	}
	if (type != 1 || (sub != 1 && sub != 2))
		return -EOPNOTSUPP;
	if (copy_from_user(&label, data, sizeof(label)))
		return -EFAULT;
	if (label.code != sub || label.handle < 1)
		return -EINVAL;
	ref = idr_find(&c->handles, label.handle);
	if (!ref)
		return -EINVAL;
	if (sub == 1) {
		label.pad = label.reserved = 0;
		label.name[sizeof(label.name) - 1] = 0;
		ref->label = label;
		atomic_inc(&c->heap->labeled);
		return 0;
	}
	memcpy(label.name, ref->label.name, sizeof(label.name));
	memcpy(label.values, ref->label.values, sizeof(label.values));
	return copy_to_user(data, &label, sizeof(label)) ? -EFAULT : 0;
}

static long cam_heap_ioctl(struct file *file, unsigned int op, unsigned long addr)
{
	struct cam_heap_client *c = file->private_data;
	struct cam_heap *h = c->heap;
	void __user *arg = (void __user *)addr;
	struct cam_ion_custom custom;
	u32 sub;
	int id, rc;

	if (!READ_ONCE(h->online))
		return -ENODEV;
	guard(mutex)(&c->lock);
	switch (op) {
	case CI_QUERY:
		rc = cam_heap_query(arg);
		break;
	case CI_ALLOC:
		rc = cam_heap_alloc(c, arg);
		break;
	case CI_FREE:
		if (get_user(id, (s32 __user *)arg))
			return -EFAULT;
		if (!id) {
			/* libion detects the legacy ABI by freeing a null handle. */
			atomic_inc(&h->probes);
			return -EINVAL;
		}
		rc = cam_heap_free(c, id);
		break;
	case CI_MAP:
	case CI_SHARE:
	case CI_IMPORT:
	case CI_SYNC:
		rc = cam_heap_fd(c, op, arg);
		break;
	case CI_CUSTOM:
		if (copy_from_user(&custom, arg, sizeof(custom)) ||
		    get_user(sub, (u32 __user *)u64_to_user_ptr(custom.data)))
			return -EFAULT;
		if (custom.type == 0 && sub < 32)
			atomic_or(BIT(sub), &h->system_ops);
		if (custom.type == 1 && sub < 32)
			atomic_or(BIT(sub), &h->mm_ops);
		rc = cam_heap_info(c, custom.type, sub, u64_to_user_ptr(custom.data));
		break;
	default:
		rc = -ENOTTY;
	}
	if (rc < 0) {
		atomic_inc(&h->failures);
		atomic_set(&h->bad_op, _IOC_NR(op));
		atomic_set(&h->error, rc);
	}
	return rc;
}

#ifdef CONFIG_COMPAT
static int cam_heap_compat_custom(struct cam_heap_client *c, u32 type, u32 sub, void __user *data)
{
	struct cam_ion_handle *ref;

	if (type == 0 && sub == 0) {
		struct compat_cam_cache_range req;
		int rc;

		if (copy_from_user(&req, data, sizeof(req)))
			return -EFAULT;
		if (req.code || req.op > 8 || req.handle <= 0)
			return -EINVAL;
		ref = idr_find(&c->handles, req.handle);
		if (!cam_cache_valid(ref, req.op, req.length))
			return -EINVAL;
		rc = dma_buf_begin_cpu_access(ref->buf, DMA_BIDIRECTIONAL);
		if (!rc)
			rc = dma_buf_end_cpu_access(ref->buf, DMA_BIDIRECTIONAL);
		if (!rc)
			atomic_inc(&c->heap->syncs);
		return rc;
	}
	if (type == 0 && sub == 4) {
		struct compat_cam_ion_name client;

		if (copy_from_user(&client, data, sizeof(client)))
			return -EFAULT;
		if (client.code != sub)
			return -EINVAL;
		memcpy(c->name, client.name, sizeof(c->name));
		c->name[sizeof(c->name) - 1] = 0;
		atomic_inc(&c->heap->named);
		return 0;
	}
	if (type == 1 && (sub == 0 || sub == 5))
		return 0;
	if (type == 1 && sub == 8) {
		if (!camera_uid() && !vcodec_uid() && !mdp_display_sid())
			return -EACCES;
		return cam_heap_compat_iova(c, data);
	}
	if (type == 1 && (sub == 1 || sub == 2)) {
		struct compat_cam_ion_label cl;

		if (copy_from_user(&cl, data, sizeof(cl)))
			return -EFAULT;
		if (cl.code != sub || cl.handle < 1)
			return -EINVAL;
		ref = idr_find(&c->handles, cl.handle);
		if (!ref)
			return -EINVAL;
		if (sub == 1) {
			ref->label.code = cl.code;
			ref->label.pad = 0;
			ref->label.handle = cl.handle;
			ref->label.reserved = 0;
			memcpy(ref->label.name, cl.name, sizeof(cl.name));
			ref->label.name[sizeof(ref->label.name) - 1] = 0;
			memcpy(ref->label.values, cl.values, sizeof(cl.values));
			atomic_inc(&c->heap->labeled);
			return 0;
		}
		memcpy(cl.name, ref->label.name, sizeof(cl.name));
		memcpy(cl.values, ref->label.values, sizeof(cl.values));
		return copy_to_user(data, &cl, sizeof(cl)) ? -EFAULT : 0;
	}
	return -EOPNOTSUPP;
}

static long cam_heap_compat_ioctl(struct file *file, unsigned int op, unsigned long addr)
{
	struct cam_heap_client *c = file->private_data;
	struct cam_heap *h = c->heap;
	void __user *arg = compat_ptr(addr);
	int rc;

	if (!READ_ONCE(h->online))
		return -ENODEV;
	switch (op) {
	case CI_FREE:
	case CI_MAP:
	case CI_SHARE:
	case CI_IMPORT:
	case CI_SYNC:
	case CI_QUERY:
		return cam_heap_ioctl(file, op, (unsigned long)arg);
	case COMPAT_CI_ALLOC: {
		struct compat_cam_ion_alloc ca;
		struct cam_ion_alloc a = {};

		guard(mutex)(&c->lock);
		if (copy_from_user(&ca, arg, sizeof(ca)))
			return -EFAULT;
		a.length = ca.length;
		a.align = ca.align;
		a.heaps = ca.heaps;
		a.flags = ca.flags;
		rc = cam_heap_alloc_core(c, &a);
		if (!rc) {
			ca.handle = a.handle;
			if (copy_to_user(arg, &ca, sizeof(ca))) {
				cam_heap_free(c, a.handle);
				rc = -EFAULT;
			}
		}
		break;
	}
	case COMPAT_CI_CUSTOM: {
		struct compat_cam_ion_custom cc;
		u32 sub;

		guard(mutex)(&c->lock);
		if (copy_from_user(&cc, arg, sizeof(cc)) ||
		    get_user(sub, (u32 __user *)compat_ptr(cc.data)))
			return -EFAULT;
		if (cc.type == 0 && sub < 32)
			atomic_or(BIT(sub), &h->system_ops);
		if (cc.type == 1 && sub < 32)
			atomic_or(BIT(sub), &h->mm_ops);
		rc = cam_heap_compat_custom(c, cc.type, sub, compat_ptr(cc.data));
		break;
	}
	default:
		rc = -ENOTTY;
		break;
	}
	if (rc < 0) {
		atomic_inc(&h->failures);
		atomic_set(&h->bad_op, _IOC_NR(op));
		atomic_set(&h->error, rc);
	}
	return rc;
}
#endif

static const struct file_operations cam_heap_ops = {
	.owner = THIS_MODULE, .open = cam_heap_open, .release = cam_heap_close,
	.unlocked_ioctl = cam_heap_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = cam_heap_compat_ioctl,
#endif
};

static int cam_heap_enable(struct cam_heap *h)
{
	int rc;

	if (h->online)
		return 0;
	if (atomic_read(&h->clients))
		return -EBUSY;
	WRITE_ONCE(h->online, true);
	rc = misc_register(&h->dev);
	if (rc)
		WRITE_ONCE(h->online, false);
	return rc;
}

static void cam_heap_drop(void *arg)
{
	struct cam_heap *h = arg;

	if (h->online) {
		WRITE_ONCE(h->online, false);
		misc_deregister(&h->dev);
	}
	cam_heap_unmap(h);
}

static int cam_heap_setup(struct device *dev, struct cam_heap **out)
{
	struct cam_heap *h;

	BUILD_BUG_ON(sizeof(struct cam_ion_alloc) != 32);
	BUILD_BUG_ON(sizeof(struct cam_ion_heap) != 52);
	BUILD_BUG_ON(sizeof(struct cam_ion_query) != 24);
	BUILD_BUG_ON(sizeof(struct cam_ion_fd) != 8);
	BUILD_BUG_ON(sizeof(struct cam_ion_custom) != 16);
	BUILD_BUG_ON(sizeof(struct cam_ion_label) != 80);
	BUILD_BUG_ON(sizeof(struct cam_ion_name) != 56);
	BUILD_BUG_ON(sizeof(struct cam_iova_request) != 56);
	BUILD_BUG_ON(offsetof(struct cam_iova_request, address) != 40);
	h = devm_kzalloc(dev, sizeof(*h), GFP_KERNEL);
	if (!h)
		return -ENOMEM;
	mutex_init(&h->map_lock);
	h->map_list = devm_kcalloc(dev, CAM_IOVA_LIMIT, sizeof(*h->map_list), GFP_KERNEL);
	if (!h->map_list)
		return -ENOMEM;
	h->dev = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "ion",
		.fops = &cam_heap_ops, .parent = dev, .mode = 0666 };
	*out = h;
	return devm_add_action_or_reset(dev, cam_heap_drop, h);
}

static int cam_heap_stats(struct cam_heap *h, char *buf, int n)
{
	int written = sysfs_emit_at(buf, n, "ion_opens=%d registered=%d clients=%d handles=%d allocs=%d imports=%d shares=%d syncs=%d failed=%d op=%d error=%d system_ops=%u mm_ops=%u mask=%u flags=%u\n",
			     atomic_read(&h->opens), h->online, atomic_read(&h->clients),
			     atomic_read(&h->active), atomic_read(&h->allocs),
			     atomic_read(&h->imports), atomic_read(&h->shares),
			     atomic_read(&h->syncs), atomic_read(&h->failures),
			     atomic_read(&h->bad_op), atomic_read(&h->error),
			     atomic_read(&h->system_ops), atomic_read(&h->mm_ops),
			     atomic_read(&h->mask), atomic_read(&h->flags));
	written += sysfs_emit_at(buf, n + written, "ion_probes=%d named=%d labeled=%d last_port=%d iovas=%d mapped=%u\n",
			atomic_read(&h->probes), atomic_read(&h->named),
			atomic_read(&h->labeled), atomic_read(&h->last_port),
			atomic_read(&h->iovas), READ_ONCE(h->map_count));
	written += sysfs_emit_at(buf, n + written, "iova_peak=%u peak_kib=%zu denied=%u\n",
				 READ_ONCE(h->peak_count), READ_ONCE(h->peak_bytes) >> 10,
				 READ_ONCE(h->map_denials));
	return written + sysfs_emit_at(buf, n + written, "rejected_port=%d rejected_sub=%d post_iovas=%d raw_iovas=%d ccu_iovas=%d first_rejection=%d bad_flags=%d\n",
				       atomic_read(&h->rejected_port), atomic_read(&h->rejected_sub),
				       atomic_read(&h->post_iovas), atomic_read(&h->raw_iovas),
				       atomic_read(&h->ccu_iovas),
				       atomic_read(&h->first_rejection) - 1, atomic_read(&h->rejected_flags));
}
#endif
