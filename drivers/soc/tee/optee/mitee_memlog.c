// SPDX-License-Identifier: GPL-2.0-only
/* MiTEE shared log ABI, based on the Google / Xiaomi 4.14 ring reader. */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/of_address.h>
#include <linux/panic_notifier.h>
#include <linux/poll.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "optee_private.h"
#include "optee_smc.h"
#include "mitee_memlog.h"

struct mitee_log_header {
	u32 alloc, put, sz;
	u32 b_alloc, b_put, b_sz;
	/* Opaque key slots, reserved bytes and runtime initialization byte.
	 * Never expose any part of the header to userspace.
	 */
	u8 opaque[345 * 2 + 256 + 1];
	u8 data[];
};

static_assert(offsetof(struct mitee_log_header, data) == 971);

struct mitee_memlog {
	struct mitee_log_header *log;
	size_t capacity;
	struct proc_dir_entry *proc;
	struct notifier_block panic;
	wait_queue_head_t mitee_log_wq;
	struct mutex reader;
	u32 get, b_get;
	bool stopping;
	u8 scratch[PAGE_SIZE];
};

static void mitee_wake(struct mitee_memlog *s)
{
	wake_up_interruptible(&s->mitee_log_wq);
}

/* The transport has one log consumer. Dispatch directly on every SMC return. */
void mitee_memlog_returned(struct optee *optee)
{
	struct mitee_memlog *s = smp_load_acquire(&optee->mitee_memlog);

	if (s)
		mitee_wake(s);
}

static int mitee_panic(struct notifier_block *nb, unsigned long event, void *data)
{
	mitee_wake(container_of(nb, struct mitee_memlog, panic));
	return NOTIFY_OK;
}

static int mitee_open(struct inode *inode, struct file *file)
{
	file->private_data = pde_data(inode);
	return nonseekable_open(inode, file);
}

static int mitee_release(struct inode *inode, struct file *file)
{
	file->private_data = NULL;
	return 0;
}

static __poll_t mitee_ready(struct mitee_memlog *s)
{
	if (READ_ONCE(s->stopping))
		return EPOLLHUP;
	if (READ_ONCE(s->log->b_put) != READ_ONCE(s->b_get) ||
	    READ_ONCE(s->log->put) != READ_ONCE(s->get))
		return EPOLLIN | EPOLLRDNORM;
	return 0;
}

static __poll_t mitee_poll(struct file *file, poll_table *wait)
{
	struct mitee_memlog *s = file->private_data;

	poll_wait(file, &s->mitee_log_wq, wait);
	return mitee_ready(s);
}

/* One serialized consumer, two producer cursors. Unsigned differences allow
 * the firmware's monotonically increasing 32-bit counters to wrap.
 */
static ssize_t mitee_copy(struct mitee_memlog *s, char __user *buf, size_t count)
{
	struct mitee_log_header *h = s->log;
	u32 sz = READ_ONCE(h->sz), b_sz = READ_ONCE(h->b_sz);
	u32 put = READ_ONCE(h->b_put);
	bool boot = put != s->b_get;
	u32 *cursor = boot ? &s->b_get : &s->get;
	u32 *reserved = boot ? &h->b_alloc : &h->alloc;
	u32 len = boot ? b_sz : sz;
	u32 get = *cursor, alloc, offset;
	size_t n;

	/* All offsets below use this validated snapshot, never reloaded sizes. */
	if (!is_power_of_2(sz) || !is_power_of_2(b_sz) ||
	    sz > s->capacity || b_sz > s->capacity - sz)
		return -EIO;
	if (!boot)
		put = READ_ONCE(h->put);
	smp_rmb();
	alloc = READ_ONCE(*reserved);
	if (alloc - put > len)
		return -EIO;
	if (alloc - get > len) {
		get = alloc - len;
		WRITE_ONCE(*cursor, get);
	}
	if (put == get)
		return -EAGAIN;
	if (put - get > len)
		return -EIO;
	offset = get & (len - 1);
	n = min(count, sizeof(s->scratch));
	n = min_t(size_t, n, min(put - get, len - offset));
	memcpy(s->scratch, h->data + (boot ? sz : 0) + offset, n);
	/* A producer reservation during the copy can invalidate this chunk. */
	smp_rmb();
	if (READ_ONCE(*reserved) - get > len)
		return -EAGAIN;
	if (copy_to_user(buf, s->scratch, n))
		return -EFAULT;
	WRITE_ONCE(*cursor, get + n);
	return n;
}

static ssize_t mitee_read(struct file *file, char __user *buf, size_t count,
			  loff_t *pos)
{
	struct mitee_memlog *s = file->private_data;
	ssize_t rc;

	if (!count)
		return 0;
	if (!(file->f_flags & O_NONBLOCK)) {
		rc = wait_event_interruptible(s->mitee_log_wq, mitee_ready(s));
		if (rc)
			return rc;
	}
	if (READ_ONCE(s->stopping))
		return -ENODEV;
	if (mutex_lock_interruptible(&s->reader))
		return -ERESTARTSYS;
	rc = mitee_copy(s, buf, count);
	mutex_unlock(&s->reader);
	return rc;
}

static const struct proc_ops mitee_ops = {
	.proc_open = mitee_open,
	.proc_read = mitee_read,
	.proc_poll = mitee_poll,
	.proc_release = mitee_release,
	.proc_lseek = NULL, /* 6.18 procfs clears FMODE_LSEEK */
};

static bool mitee_reserved(const char *name, phys_addr_t start, size_t size)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, name);
	struct resource res;
	bool valid;

	if (!np)
		return false;
	valid = of_property_read_bool(np, "no-map") &&
		!of_address_to_resource(np, 0, &res) &&
		start >= res.start && start <= res.end &&
		size - 1 <= res.end - start;
	of_node_put(np);
	return valid;
}

int mitee_memlog_probe(struct optee *optee)
{
	struct arm_smccc_res res;
	struct mitee_memlog *s;
	phys_addr_t start, end;
	size_t size;
	int rc;

	optee->smc.invoke_fn(OPTEE_SMC_GET_MITEE_LOG_BUFFER,
			     0, 0, 0, 0, 0, 0, 0, &res);
	if (res.a0 != OPTEE_SMC_RETURN_OK)
		return -ENODEV;
	if (check_add_overflow(res.a1, res.a2, &end))
		return -EINVAL;
	start = PAGE_ALIGN(res.a1);
	end = round_down(end, PAGE_SIZE);
	if (start < res.a1 || end <= start)
		return -EINVAL;
	size = end - start;
	if (!mitee_reserved("mediatek,tee-reserved", start, size) &&
	    !mitee_reserved("mediatek,tee-shm", start, size))
		return -EINVAL;

	s = kzalloc(sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->log = memremap(start, size, MEMREMAP_WB);
	if (!s->log) {
		rc = -ENOMEM;
		goto free_state;
	}
	s->capacity = size - offsetof(struct mitee_log_header, data);
	mutex_init(&s->reader);
	init_waitqueue_head(&s->mitee_log_wq);
	s->panic.notifier_call = mitee_panic;
	rc = atomic_notifier_chain_register(&panic_notifier_list, &s->panic);
	if (rc)
		goto unmap;
	s->proc = proc_create_data("mitee_log", 0444, NULL, &mitee_ops, s);
	if (!s->proc) {
		rc = -ENOMEM;
		atomic_notifier_chain_unregister(&panic_notifier_list, &s->panic);
		goto unmap;
	}
	smp_store_release(&optee->mitee_memlog, s);
	return 0;
unmap:
	memunmap(s->log);
free_state:
	kfree(s);
	return rc;
}

void mitee_memlog_remove(struct optee *optee)
{
	struct mitee_memlog *s = optee->mitee_memlog;

	if (!s)
		return;
	optee->mitee_memlog = NULL;
	atomic_notifier_chain_unregister(&panic_notifier_list, &s->panic);
	WRITE_ONCE(s->stopping, true);
	mitee_wake(s);
	proc_remove(s->proc);
	/* proc_remove drains proc callbacks, but an epoll registration can
	 * outlive them. Send the pollfree notification using the GKI wake API,
	 * then drain transient poll waiters and RCU readers before freeing.
	 */
	__wake_up(&s->mitee_log_wq, TASK_NORMAL, 0, poll_to_key(EPOLLHUP | POLLFREE));
	while (waitqueue_active(&s->mitee_log_wq))
		msleep(1);
	synchronize_rcu();
	memunmap(s->log);
	kfree(s);
}
