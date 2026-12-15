/* SPDX-License-Identifier: GPL-2.0-only */
/* Native MT6893 camera-controller ABI. The device is only usable by
 * the paired provider after a successful kernel-owned boot cycle.
 */
#ifndef CHOPIN_CCU_HAL_H
#define CHOPIN_CCU_HAL_H
#define KCC_POWER	_IOW('c', 0, int)
#define KCC_AF		_IOW('c', 8, int)
#define KCC_WAIT	_IOW('c', 9, int)
#define KCC_RUN		_IOW('c', 11, int)
#define KCC_FLUSH	_IOW('c', 19, int)
#define KCC_FPS		_IOR('c', 23, int)
#define KCC_NAMES	_IOR('c', 25, int)
#define KCC_IMPORT	_IOW('c', 27, int)
#define KCC_LOAD	_IOW('c', 30, int)
#define KCC_SEND	_IOW('c', 32, int)
#define KCC_ALLOC	_IOW('c', 33, int)
#define KCC_DEALLOC	_IOW('c', 34, int)
#define KCC_SIZES	_IOWR('c', 36, int)

struct control_work {
	u64 pool;
	u32 pool_iova, pool_size;
	u64 i2c;
	u32 i2c_iova, i2c_size;
	u64 queue[2];
	u32 queue_iova[2], queue_size[2];
	u64 log[2];
	u32 log_iova[2], log_size[2];
	s32 fd[2];
};
struct control_power {
	u32 state, freq, power, pad;
	struct control_work work;
};
struct control_alloc {
	s32 fd;
	u32 pad;
	u64 va;
	u32 aligned, addr, length, used, cached;
	u8 log, tail[3];
};
struct control_ipc {
	u32 feature, slot, command, pad;
	u64 input;
	u32 in_bytes, pad2;
	u64 output;
	u32 out_bytes, tail;
};
struct control_files {
	u32 ids[200];
};

struct control_provider {
	struct miscdevice dev;
	struct receiver *r;
	u32 users, opens, loads, imports, requests_failed, last_op, power_ops, ipcs;
	u32 ctrl_low, ref_low, log[2], requested;
	u64 requests;
	int last;
	bool active, external, internal, running;
	struct dma_buf *pinned[2];
};

static bool control_live(struct control_provider *v)
{
	struct receiver *r = v->r;

	return r->armed && v->active && !r->cam->fault && r->ccu->verified &&
	       r->ccu->refs == 3 && r->ccu->core->service->complete;
}

static void control_release_files(struct control_provider *v)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(v->pinned); i++) {
		if (v->pinned[i])
			dma_buf_put(v->pinned[i]);
		v->pinned[i] = NULL;
	}
	v->ctrl_low = v->ref_low = 0;
}

static int control_import(struct control_provider *v, void __user *data)
{
	struct cam_heap *heap = v->r->heap;
	struct control_files files;
	struct dma_buf *hold[2] = {};
	u32 low[2] = {};
	int i, k, rc = 0;

	if (v->running || copy_from_user(&files, data, sizeof(files)))
		return v->running ? -EBUSY : -EFAULT;
	guard(mutex)(&heap->map_lock);
	for (i = 0; i < ARRAY_SIZE(files.ids) && files.ids[i] != U32_MAX; i++) {
		struct dma_buf *buf = dma_buf_get(files.ids[i]);
		int slot;

		if (IS_ERR(buf)) {
			rc = PTR_ERR(buf);
			goto drop;
		}
		for (k = 0; k < heap->map_count; ++k)
			if (heap->map_list[k].buf == buf && heap->map_list[k].region == 7)
				break;
		slot = buf->size == SZ_4M ? 0 : 1;
		if (k == heap->map_count || (slot && buf->size != SZ_8M) || hold[slot]) {
			dma_buf_put(buf);
			rc = -EXDEV;
			goto drop;
		}
		low[slot] = lower_32_bits(heap->map_list[k].map.start);
		hold[slot] = buf;
	}
	if (!i) {
		rc = -EINVAL;
		goto drop;
	}
	for (k = 0; k < 2; k++) {
		if (!hold[k])
			continue;
		if (v->pinned[k])
			dma_buf_put(v->pinned[k]);
		v->pinned[k] = hold[k];
		if (!k)
			v->ctrl_low = low[k];
		else
			v->ref_low = low[k];
		v->imports++;
	}
	return 0;
drop:
	for (i = 0; i < ARRAY_SIZE(hold); i++)
		if (hold[i])
			dma_buf_put(hold[i]);
	return rc;
}

static bool control_bounds(struct control_provider *v, const struct ccu_run_buffer *args)
{
	return v->ctrl_low && v->ref_low && args->ctrl == v->ctrl_low &&
	       args->ref >= v->ref_low && args->ref - v->ref_low <= SZ_4M &&
	       IS_ALIGNED(args->ref, SZ_4M) && args->ref_mb == 4 &&
	       args->backup == v->ctrl_low + SZ_2M &&
	       v->log[0] == v->ctrl_low && v->log[1] == v->ctrl_low + SZ_1M;
}

static int control_shutdown(struct control_provider *v)
{
	struct control_core *p = v->r->ccu->core;
	int rc = 0;

	if (p->service->irq_enabled)
		rc = controller_stop_run(p->service);
	v->internal = false;
	v->running = false;
	if (!v->r->cam->fault)
		rc = controller_power_off(p) ?: rc;
	return rc;
}

static int control_set_power(struct control_provider *v, void __user *data)
{
	struct control_core *p = v->r->ccu->core;
	struct control_power power;
	int rc;

	if (copy_from_user(&power, data, sizeof(power)))
		return -EFAULT;
	if (power.state > 4)
		return -EINVAL;
	v->power_ops |= BIT(power.state);
	if (power.state == 0 || power.state == 3 || power.state == 4)
		return control_shutdown(v);
	if (!v->ctrl_low || power.work.log_iova[0] != v->ctrl_low ||
	    power.work.log_iova[1] != v->ctrl_low + SZ_1M)
		return -ERANGE;
	if (p->awake) {
		if (power.state != 2)
			return -EBUSY;
		rc = control_shutdown(v);
		if (rc)
			return rc;
	}
	rc = controller_clock(p);
	if (rc)
		return rc;
	v->log[0] = v->ctrl_low;
	v->log[1] = v->ctrl_low + SZ_1M;
	writel(v->log[0], p->regs + CCU_INFO(2));
	writel(v->log[1], p->regs + CCU_INFO(3));
	return 0;
}

static int control_start(struct control_provider *v, void __user *data)
{
	struct ccu_run_buffer args;
	struct control_core *p = v->r->ccu->core;
	int rc;

	if (!v->external || !v->internal || !p->awake || v->running)
		return -EHOSTDOWN;
	if (copy_from_user(&args, data, sizeof(args)))
		return -EFAULT;
	if (!control_bounds(v, &args))
		return -ERANGE;
	rc = controller_handshake(p->service, &args);
	if (rc)
		return control_shutdown(v) ?: rc;
	v->running = true;
	return 0;
}

static int control_send(struct control_provider *v, void __user *arg)
{
	struct control_core *p = v->r->ccu->core;
	struct control_ipc q;
	void __iomem *ram = p->data, *base;
	u32 offset, seq, val, in, out;
	u32 *bounce;
	int i, rc = 0;

	if (!v->running || !p->service->live || !p->service->ipc)
		return -EHOSTDOWN;
	if (copy_from_user(&q, arg, sizeof(q)))
		return -EFAULT;
	if (!q.feature || q.feature > 5 || (q.slot > 4 && q.slot != U32_MAX) ||
	    q.in_bytes > 5120 || q.out_bytes > 2048)
		return -EINVAL;
	in = readl(ram);
	out = readl(ram + 4);
	offset = readl(ram + 16);
	if (in != 0x80000000U + CCU_IN_BEGIN || out != 0x80000000U + CCU_OUT_BEGIN ||
	    readl(ram + 8) != CCU_IN_BEGIN || readl(ram + 12) != CCU_OUT_BEGIN ||
	    offset != CCU_IPC_BUFFER)
		return -EPROTO;
	base = ram + offset;
	seq = readl(base);
	if (readl(base + 4) != seq)
		return -EBUSY;
	bounce = kzalloc(5120, GFP_KERNEL);
	if (!bounce)
		return -ENOMEM;
	if (q.in_bytes && copy_from_user(bounce, u64_to_user_ptr(q.input), q.in_bytes)) {
		rc = -EFAULT;
		goto done;
	}
	for (i = 0; i < q.in_bytes; i += 4)
		writel(bounce[i / 4], ram + CCU_IN_BEGIN + i);
	writel(0x66669999, base + 32);
	writel(seq + 1, base);
	writel(q.feature, base + 8);
	writel(q.command, base + 12);
	writel(in, base + 16);
	writel(out, base + 20);
	writel(0, base + 24);
	writel(q.slot, base + 28);
	wmb();
	writel(readl(p->regs + 0x3c) | 1, p->regs + 0x3c);
	rc = readl_poll_timeout(base + 32, val, val != 0x66669999, 20, 300000);
	if (rc)
		goto done;
	v->ipcs++;
	for (i = 0; i < q.out_bytes; i += 4)
		bounce[i / 4] = readl(ram + CCU_OUT_BEGIN + i);
	if (q.out_bytes && copy_to_user(u64_to_user_ptr(q.output), bounce, q.out_bytes))
		rc = -EFAULT;
done:
	kfree_sensitive(bounce);
	return rc;
}

static int control_wait(struct control_provider *v, bool af, void __user *out)
{
	struct cam_event_wait arg;
	struct control_notice *n;
	long rc;

	if (copy_from_user(&arg, out, sizeof(arg)))
		return -EFAULT;
	if (af && arg.dump >= 5)
		return -EINVAL;
	{
		guard(mutex)(&v->r->cam->lock);
		if (!control_live(v))
			return -EHOSTDOWN;
		v->requests |= BIT_ULL(af ? 8 : 9);
		n = &v->r->ccu->core->service->notice[af ? 1 + arg.dump : 0];
	}
	rc = wait_event_interruptible_timeout(n->wait, atomic_read(&n->posted),
					     arg.timeout_ms ? msecs_to_jiffies(arg.timeout_ms) :
					     MAX_SCHEDULE_TIMEOUT);
	if (rc < 0)
		return rc;
	if (rc)
		arg.timing[6] = atomic_xchg(&n->posted, 0) - 4;
	return copy_to_user(out, &arg, sizeof(arg)) ? -EFAULT : 0;
}

static int control_request(struct control_provider *v, unsigned int cmd, void __user *arg)
{
	struct control_core *p = v->r->ccu->core;
	struct control_alloc mem;
	u32 value;
	int rc;

	switch (cmd) {
	case KCC_SIZES: {
		const struct ccu_segment *section = ccu_sections + 2;
		const u32 offset = 0x102061b4; /* _struct_size_map in paired ELF */
		u32 sizes[6], i;

		if (get_user(value, (u32 __user *)arg))
			return -EFAULT;
		if (!value || value > ARRAY_SIZE(sizes))
			return -EINVAL;
		if (!v->running || !controller_powered(p) ||
		    readl(p->regs + CCU_INFO(10)) != offset)
			return -EHOSTDOWN;
		/* Only the immutable table in the verified data segment.
		 * Never use an arbitrary firmware address as a read target.
		 */
		if (offset < section->address ||
		    offset - section->address > section->bytes - sizeof(sizes))
			return -ERANGE;
		for (i = 0; i < value; i++)
			sizes[i] = get_unaligned_le32(p->c->fw->data + section->offset +
						    (offset - section->address) + i * 4);
		return copy_to_user(arg, sizes, value * sizeof(u32)) ? -EFAULT : 0;
	}
	case KCC_NAMES: {
		unsigned int i;

		for (i = 0; i < ARRAY_SIZE(sensor_names); i++) {
			if (!(v->r->visible & BIT(i)))
				continue;
			if (copy_to_user(arg + 32 * i, sensor_names[i], strlen(sensor_names[i]) + 1))
				return -EFAULT;
		}
		return 0;
	}
	case KCC_IMPORT:
		return control_import(v, arg);
	case KCC_ALLOC:
	case KCC_DEALLOC:
		if (copy_from_user(&mem, arg, sizeof(mem)))
			return -EFAULT;
		if (v->running)
			return -EBUSY;
		v->requested = mem.length;
		if (mem.cached)
			return -EINVAL;
		if (cmd == KCC_ALLOC) {
			if (mem.length != SZ_8M)
				return -EINVAL;
			return controller_alloc_buf(p->c, &p->code, 0, mem.length);
		}
		if (p->awake)
			return -EBUSY;
		controller_drop_buf(&p->code);
		v->external = false;
		memset(&mem, 0, sizeof(mem));
		return copy_to_user(arg, &mem, sizeof(mem)) ? -EFAULT : 0;
	case KCC_LOAD:
		if (get_user(value, (u32 __user *)arg))
			return -EFAULT;
		if (v->running)
			return -EBUSY;
		if (value == 1) {
			rc = controller_load_external(p);
			v->external = !rc;
		} else if (!value) {
			rc = controller_load_internal(p);
			v->internal = !rc;
		} else {
			return -EINVAL;
		}
		if (!rc)
			v->loads++;
		return rc;
	case KCC_FLUSH:
		controller_notify(p->service->notice, -3);
		return 0;
	case KCC_POWER:
		return control_set_power(v, arg);
	case KCC_RUN:
		return control_start(v, arg);
	case KCC_SEND:
		return control_send(v, arg);
	default:
		return -ENOTTY;
	}
}

static long control_ioctl(struct file *file, unsigned int cmd, unsigned long data)
{
	struct control_provider *v = file->private_data;
	int rc;

	if (!camera_uid())
		return -EACCES;
	if (_IOC_TYPE(cmd) != 'c')
		return -ENOTTY;
	if (cmd == KCC_WAIT || cmd == KCC_AF)
		return control_wait(v, cmd == KCC_AF, (void __user *)data);
	guard(mutex)(&v->r->cam->lock);
	if (!control_live(v))
		return -EHOSTDOWN;
	if (_IOC_NR(cmd) < 64)
		v->requests |= BIT_ULL(_IOC_NR(cmd));
	rc = control_request(v, cmd, (void __user *)data);
	if (rc) {
		v->requests_failed++;
		v->last_op = _IOC_NR(cmd);
		v->last = rc;
	}
	return rc;
}

static int control_open(struct inode *inode, struct file *file)
{
	struct control_provider *v = container_of(file->private_data, struct control_provider, dev);

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&v->r->cam->lock);
	if (!control_live(v))
		return -EHOSTDOWN;
	if (v->users >= 64)
		return -EMFILE;
	v->users++;
	v->opens++;
	file->private_data = v;
	return 0;
}

static int control_finish(struct control_provider *v)
{
	struct control_core *p = v->r->ccu->core;
	int rc;

	if (v->users)
		return -EBUSY;
	rc = control_shutdown(v);
	if (!v->r->cam->fault) {
		control_release_files(v);
		controller_drop_buf(&p->code);
		v->external = false;
	}
	return rc;
}

static int control_close(struct inode *inode, struct file *file)
{
	struct control_provider *v = file->private_data;

	guard(mutex)(&v->r->cam->lock);
	return !--v->users ? control_finish(v) : 0;
}

static const struct file_operations control_ops = {
	.owner = THIS_MODULE, .open = control_open, .release = control_close,
	.unlocked_ioctl = control_ioctl,
};

static int control_device_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct control_provider *v;
	int rc;

	BUILD_BUG_ON(sizeof(struct control_power) != 120);
	BUILD_BUG_ON(sizeof(struct ccu_run_buffer) != 24);
	BUILD_BUG_ON(sizeof(struct control_alloc) != 40);
	BUILD_BUG_ON(sizeof(struct control_ipc) != 48);
	v = devm_kzalloc(dev, sizeof(*v), GFP_KERNEL);
	if (!v)
		return -ENOMEM;
	r->provider = v;
	v->r = r;
	v->dev = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "ccu",
		.fops = &control_ops, .parent = dev, .mode = 0600 };
	rc = misc_register(&v->dev);
	if (rc)
		return rc;
	return devm_add_action_or_reset(dev, receiver_drop, &v->dev);
}

static int control_stats(struct receiver *r, char *buf, int n)
{
	struct control_provider *v = r->provider;

	if (!v)
		return 0;
	return sysfs_emit_at(buf, n, "ccu_driver=%u opens=%u users=%u requests=%llx errors=%u op=%u last=%d power=%x length=%u imports=%u loads=%u running=%u ipcs=%u\n",
			     v->active, v->opens, v->users, v->requests, v->requests_failed,
			     v->last_op, v->last, v->power_ops, v->requested, v->imports, v->loads,
			     v->running, v->ipcs);
}
#endif
