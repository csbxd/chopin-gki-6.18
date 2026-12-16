/* SPDX-License-Identifier: GPL-2.0-only */
/* Honest zero-device /dev/apusys capability handshake node.
 * Vendor libapusys.so aborts the entire process if /dev/apusys cannot be
 * opened, even when callers (camera dual-cam calibration, CPU PDAF, AI3A)
 * have full CPU fallback paths once APUSYS_IOCTL_HANDSHAKE reports
 * dev_support = 0 (no VPU/MDLA devices present).
 */
#ifndef CHOPIN_CAM_APU_H
#define CHOPIN_CAM_APU_H

struct apusys_hs {
	u64 magic;
	u8 cmd_ver;
	u8 pad[3];
	u32 type;
	u64 dev_support;
	u32 dev_meta;
	u32 mem_support;
	u32 vlm_start;
	u32 vlm_size;
};

#define APUSYS_IOCTL_HANDSHAKE	_IOWR('A', 0, struct apusys_hs)
#define APUSYS_HANDSHAKE_BEGIN	1U
#define APUSYS_MAGIC_NUMBER	0x3d2070dULL

struct apu_stub {
	struct miscdevice misc;
	u32 opens, handshakes, denied;
};

static int apu_open(struct inode *inode, struct file *file)
{
	struct apu_stub *a = container_of(file->private_data, struct apu_stub, misc);

	WRITE_ONCE(a->opens, READ_ONCE(a->opens) + 1);
	return 0;
}

static long apu_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct apu_stub *a = container_of(file->private_data, struct apu_stub, misc);
	struct apusys_hs hs;

	if (cmd != APUSYS_IOCTL_HANDSHAKE) {
		WRITE_ONCE(a->denied, READ_ONCE(a->denied) + 1);
		return -ENODEV;
	}
	if (copy_from_user(&hs, (void __user *)arg, sizeof(hs)))
		return -EFAULT;
	if (hs.type != APUSYS_HANDSHAKE_BEGIN)
		return -ENODEV;
	memset(&hs, 0, sizeof(hs));
	hs.magic = APUSYS_MAGIC_NUMBER;
	hs.cmd_ver = 1;
	hs.type = APUSYS_HANDSHAKE_BEGIN;
	/* Advertise APUSYS_MEM_DMA so libapusys constructs a non-null dmaAllocator
	 * whose alloc() returns nullptr cleanly on -ENODEV instead of null-deref.
	 */
	hs.mem_support = BIT(1);
	if (copy_to_user((void __user *)arg, &hs, sizeof(hs)))
		return -EFAULT;
	WRITE_ONCE(a->handshakes, READ_ONCE(a->handshakes) + 1);
	return 0;
}

static const struct file_operations apu_ops = {
	.owner = THIS_MODULE,
	.open = apu_open,
	.unlocked_ioctl = apu_ioctl,
};

static int apu_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct apu_stub *a;
	int rc;

	BUILD_BUG_ON(sizeof(struct apusys_hs) != 40);
	BUILD_BUG_ON(APUSYS_IOCTL_HANDSHAKE != 0xc0284100U);
	a = devm_kzalloc(dev, sizeof(*a), GFP_KERNEL);
	if (!a)
		return -ENOMEM;
	a->misc = (struct miscdevice){
		.minor = MISC_DYNAMIC_MINOR,
		.name = "apusys",
		.fops = &apu_ops,
		.parent = dev,
		.mode = 0666,
	};
	rc = misc_register(&a->misc);
	if (rc)
		return rc;
	r->apu = a;
	return devm_add_action_or_reset(dev, receiver_drop, &a->misc);
}

static int apu_stats(struct receiver *r, char *buf, int n)
{
	struct apu_stub *a = r->apu;

	if (!a)
		return 0;
	return sysfs_emit_at(buf, n, "apusys_opens=%u handshakes=%u denied=%u\n",
			     READ_ONCE(a->opens), READ_ONCE(a->handshakes),
			     READ_ONCE(a->denied));
}
#endif
