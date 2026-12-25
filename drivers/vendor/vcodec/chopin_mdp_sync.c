// SPDX-License-Identifier: GPL-2.0-only
/* Per-open MTK MDP userspace timelines. The timeline holds one reference
 * to each outstanding point; sync_file references may outlive close().
 */
#include <linux/module.h>
#include <linux/dma-fence.h>
#include <linux/file.h>
#include <linux/miscdevice.h>
#include <linux/slab.h>
#include <linux/sync_file.h>
#include <linux/uaccess.h>
#include <linux/compat.h>

struct mdp_create {
	u32 value;
	char name[32];
	s32 fd;
};

struct mdp_point {
	struct dma_fence fence;
	spinlock_t lock;
	struct list_head node;
	u32 value;
};

struct mdp_timeline {
	struct mutex lock;
	struct list_head pending;
	u64 context;
	u32 value;
	unsigned int count;
};

static const char *mdp_sync_name(struct dma_fence *f)
{
	return "mdp_sync";
}

static const struct dma_fence_ops mdp_point_ops = {
	.get_driver_name = mdp_sync_name,
	.get_timeline_name = mdp_sync_name,
};

static int mdp_sync_open(struct inode *inode, struct file *file)
{
	struct mdp_timeline *t = kzalloc(sizeof(*t), GFP_KERNEL);

	if (!t)
		return -ENOMEM;
	mutex_init(&t->lock);
	INIT_LIST_HEAD(&t->pending);
	t->context = dma_fence_context_alloc(1);
	file->private_data = t;
	return 0;
}

static void mdp_sync_advance(struct mdp_timeline *t, bool close)
{
	struct mdp_point *pt, *next;

	list_for_each_entry_safe(pt, next, &t->pending, node) {
		if (!close && (s32)(pt->value - t->value) > 0)
			continue;
		list_del(&pt->node);
		t->count--;
		if (close)
			dma_fence_set_error(&pt->fence, -ECANCELED);
		dma_fence_signal(&pt->fence);
		dma_fence_put(&pt->fence);
	}
}

static long mdp_sync_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct mdp_timeline *t = file->private_data;
	struct mdp_create req;
	struct mdp_point *pt;
	struct sync_file *sf;
	void __user *data = (void __user *)arg;
	u32 inc;
	int fd;

	if (cmd == _IOW('W', 1, u32)) {
		if (get_user(inc, (u32 __user *)data))
			return -EFAULT;
		if (inc > INT_MAX)
			return -ERANGE;
		guard(mutex)(&t->lock);
		t->value += inc;
		mdp_sync_advance(t, false);
		return 0;
	}
	if (cmd != _IOWR('W', 0, struct mdp_create))
		return -ENOTTY;
	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0)
		return fd;
	pt = kzalloc(sizeof(*pt), GFP_KERNEL);
	if (!pt) {
		put_unused_fd(fd);
		return -ENOMEM;
	}
	pt->value = req.value;
	spin_lock_init(&pt->lock);
	dma_fence_init(&pt->fence, &mdp_point_ops, &pt->lock, t->context, req.value);
	sf = sync_file_create(&pt->fence);
	if (!sf) {
		put_unused_fd(fd);
		dma_fence_put(&pt->fence);
		return -ENOMEM;
	}
	req.fd = fd;
	guard(mutex)(&t->lock);
	if (t->count >= 1024 || copy_to_user(data, &req, sizeof(req))) {
		fput(sf->file);
		put_unused_fd(fd);
		dma_fence_put(&pt->fence);
		return t->count >= 1024 ? -ENOSPC : -EFAULT;
	}
	list_add_tail(&pt->node, &t->pending);
	t->count++;
	mdp_sync_advance(t, false);
	fd_install(fd, sf->file);
	return 0;
}

static int mdp_sync_close(struct inode *inode, struct file *file)
{
	struct mdp_timeline *t = file->private_data;

	mdp_sync_advance(t, true);
	kfree(t);
	return 0;
}

static const struct file_operations mdp_sync_fops = {
	.owner = THIS_MODULE,
	.open = mdp_sync_open,
	.unlocked_ioctl = mdp_sync_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
	.release = mdp_sync_close,
};

struct miscdevice chopin_mdp_sync_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "mdp_sync",
	.fops = &mdp_sync_fops,
};
