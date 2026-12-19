/* SPDX-License-Identifier: GPL-2.0-only */
/* The paired provider maps two 48 KiB image blocks. Its command queue
 * belongs to GCE. This interface neither submits commands nor pretends
 * that any work completed.
 */
#ifndef CHOPIN_CAM_DIP_H
#define CHOPIN_CAM_DIP_H

struct dip_setting {
	u32 offset, value;
};
#include "chopin-dip-settings.h"

struct dip_region {
	u32 kind, low;
	u64 user;
	u32 diff, reserved;
};
#define DIP6S_RESET	_IOW('D', 0, unsigned long)
#define DIP6S_WAKE	_IOWR('D', 7, unsigned long)
#define DIP6S_MEM	_IOWR('D', 14, struct dip_region)
#define DIP6S_BYTES	0xc000UL

struct dip_client {
	struct miscdevice misc;
	struct receiver *r;
	struct wakeup_source *wake;
	u32 calls, votes, opens, users, maps, windows, regions, dropped;
	u32 matches, equal, loads, passed;
	u32 exposed, resets, restored;
	u32 offsets[2], sizes[2];
	u64 requests;
	int last;
	bool verified, enabled;
};

static bool dip_powered(struct receiver *r)
{
	struct image_bus *b = r->images;
	int i;

	if (!b || !b->verified || b->active != 7 || r->mdp->post_refs != 7 ||
	    r->owned_img != IMAGE_DOMAINS || !domain_is(r, IMAGE_DOMAINS, IMAGE_DOMAINS) ||
	    r->image_isolation[0] || r->image_isolation[1] || r->image_isolation[2] ||
	    raw_display_check(r->raw, true))
		return false;
	for (i = 0; i < 2; i++)
		if ((readl(b->unit[i].pwr) & 0x111f) != 0xd ||
		    (readl(b->unit[i].cg) & IMAGE_GATES) ||
		    (readl(b->larb[i] + 0x380) & 0xff01) != 0xaa01)
			return false;
	return true;
}

static int dip_idle(struct receiver *r)
{
	if (!dip_powered(r))
		return -EHOSTDOWN;
	if (readl(r->images->unit[0].core + 0x1000) || readl(r->images->unit[1].core + 0x1000))
		return -EBUSY;
	return 0;
}

static int dip_load(struct dip_client *c)
{
	struct receiver *r = c->r;
	void __iomem *a = r->images->unit[0].core;
	void __iomem *b = r->images->unit[1].core;
	int i, rc;

	BUILD_BUG_ON(ARRAY_SIZE(k10a_dip_init) != 142);
	if (c->users)
		return -EBUSY;
	rc = dip_idle(r);
	if (rc)
		return rc;
	c->matches = c->equal = 0;
	for (i = 0; i < ARRAY_SIZE(k10a_dip_init); i++) {
		const struct dip_setting *set = k10a_dip_init + i;

		if (set->offset < 0x218 || set->offset > 0x12f0 || set->offset == 0x1000 ||
		    (set->offset & 3))
			return -EINVAL;
		writel(set->value, a + set->offset);
		writel(set->value, b + set->offset);
	}
	for (i = 0; i < ARRAY_SIZE(k10a_dip_init); i++) {
		const struct dip_setting *set = k10a_dip_init + i;
		u32 first = readl(a + set->offset);
		u32 second = readl(b + set->offset);

		c->matches += (first == set->value) + (second == set->value);
		c->equal += first == second;
	}
	c->loads++;
	if (!c->matches || c->equal != ARRAY_SIZE(k10a_dip_init))
		return -EIO;
	if (c->verified && c->matches != c->passed)
		return -EIO;
	return dip_idle(r);
}

/* The paired DIP_RESET_BY_HWMODULE identifies the two cores as 1
 * and 5. Restore only the requested idle, as-yet-unmapped core using
 * the same defaults and readback criteria as the isolated cold load.
 */
static int dip_restore(struct dip_client *c, u32 module)
{
	void __iomem *base;
	u32 match = 0;
	int i, rc, id;

	if (module != 1 && module != 5)
		return -EINVAL;
	id = module == 5;
	if (!c->verified || !c->users || c->votes || (c->exposed & BIT(id)))
		return -EBUSY;
	rc = dip_idle(c->r);
	if (rc)
		return rc;
	base = c->r->images->unit[id].core;
	for (i = 0; i < ARRAY_SIZE(k10a_dip_init); i++)
		writel(k10a_dip_init[i].value, base + k10a_dip_init[i].offset);
	for (i = 0; i < ARRAY_SIZE(k10a_dip_init); i++)
		match += readl(base + k10a_dip_init[i].offset) == k10a_dip_init[i].value;
	if (match * 2 != c->passed)
		return -EIO;
	rc = dip_idle(c->r);
	if (rc)
		return rc;
	c->resets++;
	c->restored |= BIT(id);
	return 0;
}

static int dip_trial(struct receiver *r)
{
	struct dip_client *c = r->dip;
	int rc;

	if (!c || !r->images->verified || c->verified || r->armed || r->held ||
	    r->cam->fault || READ_ONCE(r->heap->map_count) ||
	    (!r->heap->online && atomic_read(&r->heap->clients)))
		return -EBUSY;
	rc = raw_session_start(r->raw, false);
	if (rc)
		return rc;
	rc = image_start(r->images, false);
	if (!rc) {
		rc = dip_load(c);
		rc = image_stop(r->images) ?: rc;
	}
	if (!r->cam->fault && !r->owned_img)
		rc = raw_session_stop(r->raw) ?: rc;
	c->last = rc;
	if (!rc) {
		c->passed = c->matches;
		c->verified = true;
	}
	return rc;
}

static bool dip_live(struct dip_client *c)
{
	return c->enabled && c->verified && isp_ready(c->r) && dip_powered(c->r);
}

static int dip_open(struct inode *inode, struct file *file)
{
	struct dip_client *c = container_of(file->private_data, struct dip_client, misc);
	int rc;

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&c->r->cam->lock);
	if (!dip_live(c))
		return -EHOSTDOWN;
	if (c->users >= 128)
		return -EMFILE;
	if (!c->users) {
		rc = dip_load(c);
		if (rc)
			return c->last = rc;
	}
	c->users++;
	c->opens++;
	file->private_data = c;
	return 0;
}

static int dip_release(struct inode *inode, struct file *file)
{
	struct dip_client *c = file->private_data;

	guard(mutex)(&c->r->cam->lock);
	if (!--c->users) {
		if (c->votes)
			__pm_relax(c->wake);
		c->votes = 0;
		c->exposed = 0;
		memset(c->offsets, 0, sizeof(c->offsets));
		memset(c->sizes, 0, sizeof(c->sizes));
	}
	return 0;
}

/* Keep diagnostic ranges relative to a live DMA-BUF. Never dereference
 * HAL virtual addresses, retain them, or map the caller's physical input.
 */
static int dip_set_region(struct dip_client *c, const struct dip_region *v)
{
	struct cam_heap *h = c->r->heap;
	unsigned int j;

	if (v->kind < 1 || v->kind > 2 || !v->user)
		return -EINVAL;
	guard(mutex)(&h->map_lock);
	for (j = 0; j < h->map_count; j++) {
		struct cam_iova_item *entry = &h->map_list[j];
		u32 low = lower_32_bits(entry->map.start);
		u32 offset;

		if (entry->region || v->low < low || v->low - low >= entry->buf->size)
			continue;
		offset = v->low - low;
		c->offsets[v->kind - 1] = offset;
		c->sizes[v->kind - 1] = entry->buf->size - offset;
		c->regions |= BIT(v->kind - 1);
		return 0;
	}
	return -ENOENT;
}

static long dip_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct dip_client *c = file->private_data;
	struct dip_region range;
	void __user *data = (void __user *)arg;
	u32 on;
	int rc;

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&c->r->cam->lock);
	if (!dip_live(c))
		return -EHOSTDOWN;
	if (_IOC_TYPE(cmd) != 'D')
		return -ENOTTY;
	if (_IOC_NR(cmd) < 64)
		c->requests |= BIT_ULL(_IOC_NR(cmd));
	switch (cmd) {
	case DIP6S_RESET:
		if (get_user(on, (u32 __user *)data))
			return -EFAULT;
		rc = dip_restore(c, on);
		break;
	case DIP6S_WAKE:
		if (get_user(on, (u32 __user *)data))
			return -EFAULT;
		if (on > 1 || (c->votes >= 4096 && on))
			return -EINVAL;
		if (on) {
			if (!c->votes++)
				__pm_stay_awake(c->wake);
		} else if (c->votes && !--c->votes) {
			__pm_relax(c->wake);
		}
		c->calls++;
		return 0;
	case DIP6S_MEM:
		if (copy_from_user(&range, data, sizeof(range)))
			return -EFAULT;
		rc = dip_set_region(c, &range);
		break;
	default:
		rc = -ENOTTY;
	}
	if (rc) {
		c->dropped++;
		c->last = rc;
	}
	return rc;
}

static int dip_mmap(struct file *file, struct vm_area_struct *area)
{
	struct dip_client *c = file->private_data;
	unsigned long idx = area->vm_pgoff;
	int id, rc;

	if (!camera_uid() || (area->vm_flags & VM_EXEC) || !(area->vm_flags & VM_SHARED))
		return -EACCES;
	if (area->vm_end - area->vm_start != DIP6S_BYTES)
		return -EINVAL;
	if (idx == (0x15021000UL >> PAGE_SHIFT))
		id = 0;
	else if (idx == (0x15821000UL >> PAGE_SHIFT))
		id = 1;
	else
		return -EINVAL;
	guard(mutex)(&c->r->cam->lock);
	if (!dip_live(c))
		return -EHOSTDOWN;
	vm_flags_clear(area, VM_MAYEXEC);
	vm_flags_set(area, VM_IO | VM_DONTEXPAND | VM_DONTDUMP | VM_DONTCOPY);
	area->vm_page_prot = pgprot_device(area->vm_page_prot);
	rc = io_remap_pfn_range(area, area->vm_start, idx, DIP6S_BYTES, area->vm_page_prot);
	if (!rc) {
		c->windows |= BIT(id);
		c->exposed |= BIT(id);
		c->maps++;
	}
	return rc;
}

static const struct file_operations dip_ops = {
	.owner = THIS_MODULE, .open = dip_open, .release = dip_release,
	.unlocked_ioctl = dip_ioctl, .mmap = dip_mmap,
};
static int dip_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct dip_client *c;
	int rc;

	BUILD_BUG_ON(sizeof(struct dip_region) != 24);
	c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	r->dip = c;
	c->r = r;
	c->wake = wakeup_source_register(dev, "chopin-camera-dip");
	if (!c->wake)
		return -ENOMEM;
	rc = devm_add_action_or_reset(dev, isp_drop_wake, c->wake);
	if (rc)
		return rc;
	c->misc = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "camera-dip",
		.fops = &dip_ops, .parent = dev, .mode = 0600 };
	rc = misc_register(&c->misc);
	if (rc)
		return rc;
	return devm_add_action_or_reset(dev, receiver_drop, &c->misc);
}

static int dip_stats(struct receiver *r, char *buf, int n)
{
	struct dip_client *c = r->dip;

	if (!c)
		return 0;
	return sysfs_emit_at(buf, n, "dip_ready=%u enabled=%u loads=%u matches=%u equal=%u users=%u opens=%u requests=%llx votes=%u wake_calls=%u mappings=%u windows=%x regions=%x errors=%u last=%d resets=%u restored=%x\n",
			     c->verified, c->enabled, c->loads, c->matches, c->equal, c->users, c->opens,
			     c->requests, c->votes, c->calls, c->maps, c->windows, c->regions,
			     c->dropped, c->last, c->resets, c->restored);
}
#endif
