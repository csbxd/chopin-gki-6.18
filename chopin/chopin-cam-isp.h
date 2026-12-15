/* SPDX-License-Identifier: GPL-2.0-only */
/* ISP6s operations for the paired 64-bit K10A camera provider. */
#ifndef CHOPIN_CAM_ISP_H
#define CHOPIN_CAM_ISP_H
#ifdef __KERNEL__
#include <linux/ktime.h>
#include <asm/sysreg.h>
#endif

struct isp_level {
	u32 current_mhz, target_mhz;
};
struct isp_bw {
	u32 peak, avg;
};
struct isp_pm_qos_info {
	u32 module;
	struct isp_bw port_bw[32];
};
struct isp_sv_pm_qos_info {
	u32 module;
	struct isp_bw port_bw[2];
};
#define K10A_ISP_RESET	     _IOW('k', 0, unsigned long)
#define K10A_ISP_DROP_FRAME  _IOWR('k', 12, unsigned long)
#define K10A_ISP_WAKE	     _IOWR('k', 13, unsigned long)
#define K10A_ISP_DFS_CTRL    _IOWR('k', 19, u32)
#define K10A_ISP_UPDATE	     _IOWR('k', 20, u32)
#define K10A_ISP_RATES	     _IOWR('k', 21, struct isp_rates)
#define K10A_ISP_CURRENT     _IOWR('k', 22, struct isp_level)
#define K10A_ISP_GLOBAL_TIME _IOWR('k', 23, u64)
#define K10A_ISP_VF	     _IOW('k', 24, unsigned long)
#define K10A_ISP_PM_QOS	     _IOWR('k', 35, u32)
#define K10A_SV_PM_QOS	     _IOWR('k', 36, u32)
#define K10A_ISP_PM_QOS_INFO _IOWR('k', 37, struct isp_pm_qos_info)
#define K10A_SV_PM_QOS_INFO  _IOWR('k', 38, struct isp_sv_pm_qos_info)
#define K10A_SV_UPDATE	     _IOWR('k', 39, u32)
#define K10A_SV_CURRENT	     _IOWR('k', 40, struct isp_level)
#define K10A_SV_RATES	     _IOWR('k', 41, struct isp_rates)
#define K10A_ISP_HWP1DONE    _IOWR('k', 43, unsigned char *)
#define K10A_ISP_VIRTUAL     _IOWR('k', 49, unsigned long)

static int isp_global_time(struct receiver *r, void __user *out)
{
	u64 ticks[2], global[2];
	u64 now_cnt, freq, mono, boot, delta_ns;

	if (copy_from_user(ticks, out, sizeof(ticks)))
		return -EFAULT;
#ifdef __KERNEL__
	now_cnt = read_sysreg(cntvct_el0);
	freq = read_sysreg(cntfrq_el0);
#else
	now_cnt = ticks[0];
	freq = 13000000ULL;
#endif
	mono = ktime_get_mono_fast_ns();
	boot = ktime_get_boot_fast_ns();
	if (!freq)
		freq = 13000000ULL;
	if (now_cnt >= ticks[0]) {
		delta_ns = mult_frac(now_cnt - ticks[0], NSEC_PER_SEC, freq);
		global[0] = mono > delta_ns ? (mono - delta_ns) / 1000ULL : 0;
		global[1] = boot > delta_ns ? (boot - delta_ns) / 1000ULL : 0;
	} else {
		delta_ns = mult_frac(ticks[0] - now_cnt, NSEC_PER_SEC, freq);
		global[0] = (mono + delta_ns) / 1000ULL;
		global[1] = (boot + delta_ns) / 1000ULL;
	}
	if (copy_to_user(out, global, sizeof(global)))
		return -EFAULT;
	r->isp_times++;
	return 0;
}

static bool isp_ready(struct receiver *r)
{
	struct cam_raw *s = r->raw;

	return r->armed && r->isp_enabled && !r->cam->fault && s &&
	       r->irq && r->irq->access && r->irq->active == K10A_ISP_MASK &&
	       s->routes_ok && s->endpoints == 15 && r->mdp->test_ok && r->mdp->pm_on &&
	       !raw_display_check(s, true) && !(readl(r->cg) & RAW_MAIN_GATE);
}

static int isp_open(struct inode *inode, struct file *file)
{
	struct receiver *r = container_of(file->private_data, struct receiver, isp);

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&r->cam->lock);
	if (!isp_ready(r))
		return -EHOSTDOWN;
	if (r->isp_users >= 128)
		return -EMFILE;
	r->isp_opens++;
	r->isp_users++;
	file->private_data = r;
	return 0;
}

static int isp_close(struct inode *inode, struct file *file)
{
	struct receiver *r = file->private_data;

	guard(mutex)(&r->cam->lock);
	if (!--r->isp_users)
		isp_wake_end(r->irq);
	return 0;
}

static int isp_event_register(struct isp_interrupts *hw, void __user *arg)
{
	struct cam_event_key key;
	unsigned int i;

	if (copy_from_user(&key, arg, sizeof(key)))
		return -EFAULT;
	key.name[sizeof(key.name) - 1] = '\0';
	for (i = 1; i < hw->keys; ++i)
		if (!strcmp(key.name, hw->names[i]))
			break;
	if (i >= ISP6S_KEYS)
		return -ENOSPC;
	key.id = i;
	if (copy_to_user(arg, &key, sizeof(key)))
		return -EFAULT;
	if (i == hw->keys) {
		strscpy(hw->names[i], key.name, sizeof(hw->names[i]));
		hw->keys++;
	}
	return 0;
}

static int isp_event_control(struct isp_interrupts *hw, unsigned int cmd, void __user *arg)
{
	struct cam_event_wait req;
	struct cam_event_clear clear;
	struct isp_event_queue *q;
	u32 id, count;

	switch (cmd) {
	case ISP6S_NAME:
		return isp_event_register(hw, arg);
	case ISP6S_CLEAR:
		if (copy_from_user(&clear, arg, sizeof(clear)))
			return -EFAULT;
		if (clear.source >= K10A_ISP_LINES || clear.key >= hw->keys || clear.kind >= 2)
			return -EINVAL;
		q = &hw->source[clear.source].queue;
		atomic_andnot(clear.mask, &q->status[clear.kind][clear.key]);
		return 0;
	case ISP6S_FLUSH:
		if (copy_from_user(&req, arg, sizeof(req)))
			return -EFAULT;
		if (req.source >= K10A_ISP_LINES || req.key >= hw->keys || req.kind >= 2 || !req.mask)
			return -EINVAL;
		/* A flush explicitly wakes this client only. It must never
		 * increment the hardware, SOF or frame completion counters.
		 */
		q = &hw->source[req.source].queue;
		atomic_inc(&q->flushes);
		atomic_or(req.mask, &q->status[req.kind][req.key]);
		wake_up_interruptible_all(&q->wait);
		return 0;
	case ISP6S_VRESET:
		for (id = 0; id < K10A_ISP_LINES; ++id)
			atomic_set(&hw->source[id].queue.vsync, 0);
		return 0;
	case ISP6S_SOF:
	case ISP6S_VSYNC:
		if (get_user(id, (u32 __user *)arg))
			return -EFAULT;
		if (id >= K10A_ISP_LINES)
			return -EINVAL;
		q = &hw->source[id].queue;
		count = cmd == ISP6S_SOF ? atomic_read(&q->sof) : atomic_read(&q->vsync);
		return put_user(count, (u32 __user *)arg);
	}
	return -ENOTTY;
}

static int isp_wait(struct receiver *r, void __user *out)
{
	struct cam_event_wait w;

	if (copy_from_user(&w, out, sizeof(w)))
		return -EFAULT;
	{
		guard(mutex)(&r->cam->lock);
		if (!isp_ready(r))
			return -EHOSTDOWN;
		r->isp_requests |= BIT_ULL(_IOC_NR(ISP6S_WAIT));
		if (w.source >= K10A_ISP_LINES || w.key >= r->irq->keys)
			return -EINVAL;
	}
	/* Do not hold the provider lock while a separate client is
	 * waiting to issue a flush or to program the next frame.
	 */
	return isp_event_consume(&r->irq->source[w.source].queue, &w);
}

static int isp_viewfinder(struct receiver *r, void __user *data)
{
	u32 args[2], val;
	struct isp_source *p;
	void __iomem *vf;
	bool enable;

	if (copy_from_user(args, data, sizeof(args)))
		return -EFAULT;
	if (args[1] < 7 || args[1] > 17)
		return -EINVAL;
	p = &r->irq->source[args[1] - 7];
	if (p->sv ? (args[0] != 10 && args[0] != 11) : args[0] > 1)
		return -EINVAL;
	enable = args[0] & 1;
	if (enable && !ov_stream_allowed(r))
		return -EACCES;
	vf = p->base + (p->sv ? 0x134 : 0x1f04);
	val = readl(vf);
	writel(enable ? val | BIT(0) : val & ~BIT(0), vf);
	if (!!(readl(vf) & BIT(0)) != enable) {
		r->view_fail++;
		return -EIO;
	}
	if (enable) {
		if (!p->sv)
			r->irq->vf_stop &= ~BIT(args[1] - 7);
		r->view_on++;
	} else {
		r->view_off++;
		if (!p->sv && (val & 1))
			return isp_vf_drain(r->irq, args[1] - 7);
	}
	return 0;
}

static long isp_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct receiver *r = file->private_data;
	struct isp_level level;
	void __user *out = (void __user *)arg;
	u32 word, pair[2];
	int rc;

	if (!camera_uid())
		return -EACCES;
	if (cmd == ISP6S_WAIT)
		return isp_wait(r, out);
	guard(mutex)(&r->cam->lock);
	if (!isp_ready(r)) {
		if (cmd == K10A_ISP_RESET)
			r->reset_blocked++;
		return -EHOSTDOWN;
	}
	if (_IOC_TYPE(cmd) != 'k')
		return -ENOTTY;
	if (_IOC_NR(cmd) < 64)
		r->isp_requests |= BIT_ULL(_IOC_NR(cmd));
	switch (cmd) {
	case K10A_ISP_VF:
		return isp_viewfinder(r, out);
	case K10A_ISP_GLOBAL_TIME:
		return isp_global_time(r, out);
	case K10A_ISP_DROP_FRAME:
		if (get_user(word, (u32 __user *)out))
			return -EFAULT;
		if (word >= K10A_ISP_LINES)
			return -EINVAL;
		return put_user(0U, (u32 __user *)out) ? -EFAULT : 0;
	case K10A_ISP_HWP1DONE:
		if (get_user(word, (u32 __user *)out))
			return -EFAULT;
		if (word >= K10A_ISP_LINES)
			return -EINVAL;
		return put_user(r->irq->source[word].completed, (u32 __user *)out) ? -EFAULT : 0;
	case K10A_ISP_PM_QOS:
	case K10A_SV_PM_QOS:
		if (copy_from_user(pair, out, sizeof(pair)))
			return -EFAULT;
		r->isp_qos++;
		return 0;
	case K10A_ISP_PM_QOS_INFO: {
		struct isp_pm_qos_info info;

		BUILD_BUG_ON(sizeof(info) != 260);
		if (copy_from_user(&info, out, sizeof(info)))
			return -EFAULT;
		r->isp_qos++;
		return 0;
	}
	case K10A_SV_PM_QOS_INFO: {
		struct isp_sv_pm_qos_info info;

		BUILD_BUG_ON(sizeof(info) != 20);
		if (copy_from_user(&info, out, sizeof(info)))
			return -EFAULT;
		r->isp_qos++;
		return 0;
	}
	case K10A_ISP_VIRTUAL:
		if (copy_from_user(pair, out, sizeof(pair)))
			return -EFAULT;
		if (pair[0] >= 3)
			return -EINVAL;
		r->buffers->virtual_count[pair[0]] = pair[1];
		return 0;
	case K10A_ISP_BUFFER:
	case K10A_ISP_IMPORT:
	case K10A_ISP_FREE:
	case K10A_ISP_FREE_NODE:
	case K10A_ISP_NOTE:
		return isp_buffer_ioctl(r, cmd, out);
	case ISP6S_NAME:
	case ISP6S_CLEAR:
	case ISP6S_FLUSH:
	case ISP6S_SOF:
	case ISP6S_VSYNC:
	case ISP6S_VRESET:
		return isp_event_control(r->irq, cmd, out);
	case K10A_ISP_WAKE:
	case K10A_ISP_RESET:
		/* The native ioctl encodes unsigned long, but passes one u32. */
		if (get_user(word, (u32 __user *)out))
			return -EFAULT;
		if (cmd == K10A_ISP_WAKE)
			return isp_wake_change(r->irq, word);
		r->reset_calls++;
		rc = word < 7 || word > 17 ? -EINVAL : isp_idle_reset(r->irq, word - 7);
		if (rc) {
			r->reset_failed++;
			r->reset_node = word < 18 ? word : 18;
			r->reset_errno = rc;
		}
		return rc;
	case K10A_ISP_DFS_CTRL:
		if (get_user(word, (u32 __user *)out))
			return -EFAULT;
		r->isp_qos++;
		return 0;
	case K10A_ISP_UPDATE:
	case K10A_SV_UPDATE:
		if (get_user(word, (u32 __user *)out))
			return -EFAULT;
		/* This board advertises exactly one clock. Accept a request
		 * only when the live PLL and divisor deliver it already.
		 */
		rc = isp_level_mhz(r);
		if (rc < 0)
			return rc;
		if (word != rc)
			return -ERANGE;
		r->isp_rate_mhz = word;
		r->isp_votes++;
		return 0;
	case K10A_ISP_RATES:
	case K10A_SV_RATES:
		rc = isp_rate(r, out, true);
		break;
	case K10A_ISP_CURRENT:
	case K10A_SV_CURRENT:
		rc = isp_level_mhz(r);
		if (rc < 0)
			break;
		level.current_mhz = rc;
		level.target_mhz = rc;
		rc = copy_to_user(out, &level, sizeof(level)) ? -EFAULT : 0;
		break;
	default:
		r->isp_unknown++;
		return -ENOTTY;
	}
	if (!rc)
		r->isp_clocks++;
	return rc;
}

/* Only the exact three RAW pairs and eight video windows. No mapping
 * of the clock, IOMMU, shared SMI, panel or adjacent reserved ranges.
 * Each VMA holds the file, pinning all power votes until its release.
 */
static int isp_region(unsigned long pfn, unsigned long bytes)
{
	unsigned int bank;

	for (bank = 0; bank < 3; ++bank) {
		unsigned long slots = (0x1a030000UL + 0x20000UL * bank) >> PAGE_SHIFT;

		if (bytes == 0x8000 && pfn == slots)
			return 7 + bank;
		if (bytes == 0x8000 && pfn == slots + (0x8000 >> PAGE_SHIFT))
			return 4 + bank;
	}
	for (bank = 0; bank < 8; ++bank)
		if (bytes == 0x1000 && pfn == (0x1a090000UL >> PAGE_SHIFT) + bank)
			return 10 + bank;
	return -EINVAL;
}

static int isp_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct receiver *r = file->private_data;
	unsigned long size = vma->vm_end - vma->vm_start;
	int region, rc;

	if (!camera_uid() || (vma->vm_flags & VM_EXEC) || !(vma->vm_flags & VM_SHARED))
		return -EACCES;
	guard(mutex)(&r->cam->lock);
	if (!isp_ready(r))
		return -EHOSTDOWN;
	r->isp_map_calls++;
	region = isp_region(vma->vm_pgoff, size);
	if (region < 0)
		return region;
	if (readl(r->cg) & K10A_CAMSV_GATES)
		return -EHOSTDOWN;
	vm_flags_clear(vma, VM_MAYEXEC);
	vm_flags_set(vma, VM_IO | VM_DONTEXPAND | VM_DONTDUMP | VM_DONTCOPY);
	vma->vm_page_prot = pgprot_device(vma->vm_page_prot);
	rc = io_remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff, size, vma->vm_page_prot);
	if (rc)
		return rc;
	r->isp_windows |= BIT(region);
	r->irq->maps++;
	return 0;
}

static const struct file_operations isp_ops = {
	.owner = THIS_MODULE, .open = isp_open, .release = isp_close,
	.unlocked_ioctl = isp_ioctl, .mmap = isp_mmap,
};
#endif
