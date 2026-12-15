/* SPDX-License-Identifier: GPL-2.0-only */
/* ISP6s operations for the paired 64-bit K10A camera provider. */
#ifndef CHOPIN_CAM_ISP_H
#define CHOPIN_CAM_ISP_H

struct isp_level {
	u32 current_mhz, target_mhz;
};
#define K10A_ISP_RESET	  _IOW('k', 0, unsigned long)
#define K10A_ISP_WAKE	  _IOWR('k', 13, unsigned long)
#define K10A_ISP_RATES	  _IOWR('k', 21, struct isp_rates)
#define K10A_ISP_CURRENT  _IOWR('k', 22, struct isp_level)
#define K10A_SV_CURRENT	  _IOWR('k', 40, struct isp_level)
#define K10A_SV_RATES	  _IOWR('k', 41, struct isp_rates)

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

static long isp_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct receiver *r = file->private_data;
	struct isp_level level;
	void __user *out = (void __user *)arg;
	u32 word;
	int rc;

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&r->cam->lock);
	if (!isp_ready(r))
		return -EHOSTDOWN;
	if (_IOC_TYPE(cmd) != 'k')
		return -ENOTTY;
	if (_IOC_NR(cmd) < 64)
		r->isp_requests |= BIT_ULL(_IOC_NR(cmd));
	switch (cmd) {
	case K10A_ISP_WAKE:
	case K10A_ISP_RESET:
		/* The native ioctl encodes unsigned long, but passes one u32. */
		if (get_user(word, (u32 __user *)out))
			return -EFAULT;
		if (cmd == K10A_ISP_WAKE)
			return isp_wake_change(r->irq, word);
		if (word < 7 || word > 17)
			return -EINVAL;
		return isp_idle_reset(r->irq, word - 7);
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
