// SPDX-License-Identifier: GPL-2.0-only
/* MT6893 voice parameter window. Read the same LK v3 cache layout as
 * ccci_util before the modem consumes it. Never map a caller-supplied PFN.
 */
#include <linux/miscdevice.h>
#include <linux/of_address.h>
#include <linux/unaligned.h>
#include <linux/mm.h>
#include <linux/compat.h>

#define USIP_USER 24 /* SMEM_USER_RAW_USIP */
#define AP_BYTES 0x30000
#define CACHE_BASE 0x70000000
#define CACHE_SIZE 0x3560000
#define TAG_BASE 0xbff70000
#define TAG_BYTES SZ_64K

static phys_addr_t usip;
static u32 enhancement;

static long usip_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *ptr = (void __user *)arg;
	u32 value;

	switch (cmd) {
	case _IOWR('D', 0xf0, u64):
		return put_user((u64)AP_BYTES, (u64 __user *)ptr);
	case _IOWR('D', 0xf1, u64):
		return put_user(READ_ONCE(enhancement), (u32 __user *)ptr);
	case _IOWR('D', 0xf2, u64):
		if (get_user(value, (u32 __user *)ptr))
			return -EFAULT;
		WRITE_ONCE(enhancement, value);
		return 0;
	default:
		return -ENOTTY;
	}
}

static int usip_map(struct file *file, struct vm_area_struct *vma)
{
	if (vma->vm_flags & VM_EXEC)
		return -EPERM;
	vm_flags_clear(vma, VM_MAYEXEC);
	vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP);
	vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
	return vm_iomap_memory(vma, usip, AP_BYTES);
}

static const struct file_operations usip_ops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = usip_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
	.mmap = usip_map,
};

static struct miscdevice usip_dev = {
	.name = "usip", .minor = MISC_DYNAMIC_MINOR, .fops = &usip_ops,
};

static bool reserved(const char *compat, phys_addr_t base, size_t size)
{
	struct device_node *np __free(device_node) =
		of_find_compatible_node(NULL, NULL, compat);
	struct resource res;

	return np && of_property_read_bool(np, "no-map") &&
	       !of_address_to_resource(np, 0, &res) &&
	       res.start == base && resource_size(&res) == size;
}

struct tag {
	char name[64];
	__le32 offset, size, next;
};
struct cache {
	__le64 address;
	__le32 offset, bytes, id, pad;
};

int __init chopin_usip_init(void)
{
	struct device_node *np __free(device_node) = of_find_node_by_path("/chosen");
	const u8 *info;
	void __iomem *base;
	struct tag t;
	struct cache bank = {}, item;
	u32 pos = 0, layout = 0, bytes = 0, count, i, len;
	int n, ret = -ENODEV;

	if (!np || !reserved("mediatek,ccci_tag_mem", TAG_BASE, TAG_BYTES) ||
	    !reserved("mediatek,ap_md_c_smem", CACHE_BASE, CACHE_SIZE))
		return -ENODEV;
	info = of_get_property(np, "ccci,modem_info_v2", &n);
	if (!info || n < 24 || get_unaligned_le64(info) != TAG_BASE ||
	    get_unaligned_le32(info + 16) != 3)
		return -EINVAL;
	len = get_unaligned_le32(info + 8);
	count = get_unaligned_le32(info + 20);
	if (len > TAG_BYTES || len < sizeof(t) || count > len / sizeof(t))
		return -EINVAL;
	base = ioremap_wc(TAG_BASE, TAG_BYTES);
	if (!base)
		return -ENOMEM;
	for (i = 0; i < count; ++i) {
		u32 start, size;

		if (pos > len - sizeof(t))
			goto out;
		memcpy_fromio(&t, base + pos, sizeof(t));
		start = le32_to_cpu(t.offset);
		size = le32_to_cpu(t.size);
		if (start > len || size > len - start)
			goto out;
		if (!strncmp(t.name, "md1_bank4_cache_info", sizeof(t.name)) &&
		    size == sizeof(bank))
			memcpy_fromio(&bank, base + start, sizeof(bank));
		if (!strncmp(t.name, "md1_bank4_cache_layout", sizeof(t.name))) {
			layout = start;
			bytes = size;
		}
		pos = le32_to_cpu(t.next);
	}
	if (le64_to_cpu(bank.address) != CACHE_BASE || le32_to_cpu(bank.bytes) > CACHE_SIZE ||
	    bytes % sizeof(item) || bytes / sizeof(item) != le32_to_cpu(bank.id))
		goto out;
	for (i = 0; i < bytes; i += sizeof(item)) {
		u32 offset, size;

		memcpy_fromio(&item, base + layout + i, sizeof(item));
		if (le32_to_cpu(item.id) != USIP_USER)
			continue;
		offset = le32_to_cpu(item.offset);
		size = le32_to_cpu(item.bytes);
		if (!PAGE_ALIGNED(offset) || size < AP_BYTES ||
		    offset > le32_to_cpu(bank.bytes) || size > le32_to_cpu(bank.bytes) - offset)
			goto out;
		usip = CACHE_BASE + offset;
		ret = misc_register(&usip_dev);
		break;
	}
out:
	iounmap(base);
	return ret;
}
