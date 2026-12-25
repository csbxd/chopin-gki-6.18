// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 pool protocol and two independent, fixed-record readers. */
#include <linux/miscdevice.h>
#include <linux/poll.h>
#include <linux/unaligned.h>
#include "bridge.h"
#include "elliptic_device.h"
#include "elliptic_mixer_controls.h"

struct frame {
	u8 data[ELLIPTIC_MSG_BUF_SIZE];
};
struct reader {
	struct miscdevice misc;
	DECLARE_KFIFO(queue, struct frame, 8);
	wait_queue_head_t wait;
	spinlock_t lock;
	bool open, cancel;
};
static struct reader readers[2];
static void __iomem *debug;
static phys_addr_t debug_phys;
static size_t debug_size;
static u16 cursor;

int32_t elliptic_data_write(uint32_t id, const char *data, size_t size)
{
	struct {
		__le32 id, len;
		u8 data[32];
	} msg = { .id = cpu_to_le32(id), .len = cpu_to_le32(size) };

	if (size > sizeof(msg.data))
		return -EMSGSIZE;
	if (size)
		memcpy(msg.data, data, size);
	return chopin_scp_audio_send(4, &msg, sizeof(msg));
}

static void distribute(const u8 *data, size_t size)
{
	struct frame frame = {};
	unsigned int i;

	if (!size || size > sizeof(frame.data))
		return;
	memcpy(frame.data, data, size);
	for (i = 0; i < ARRAY_SIZE(readers); ++i) {
		struct reader *r = &readers[i];

		scoped_guard(spinlock_irqsave, &r->lock) {
			if (!r->open)
				continue;
			if (kfifo_is_full(&r->queue))
				kfifo_skip(&r->queue);
			kfifo_put(&r->queue, frame);
		}
		wake_up_interruptible(&r->wait);
	}
}

static void consume(const u8 *p, size_t len)
{
	static const u8 objects[] = {
		[11] = ELLIPTIC_OBJ_ID_CALIBRATION_DATA,
		[12] = ELLIPTIC_OBJ_ID_VERSION_INFO,
		[14] = ELLIPTIC_OBJ_ID_BRANCH_INFO,
		[15] = ELLIPTIC_OBJ_ID_CALIBRATION_V2_DATA,
		[17] = ELLIPTIC_OBJ_ID_DIAGNOSTICS_DATA,
		[18] = ELLIPTIC_OBJ_ID_TAG_INFO,
	};
	struct elliptic_shared_data_block *obj;
	u32 id = get_unaligned_le32(p);
	u16 bytes = get_unaligned_le16(p + 6);

	if (len < 8 || bytes > len - 8)
		return;
	if (id == ELLIPTIC_ULTRASOUND_PARAM_ID_ENGINE_DATA) {
		distribute(p + 8, bytes);
		return;
	}
	if (id >= ARRAY_SIZE(objects) || !objects[id])
		return;
	obj = elliptic_get_shared_obj(objects[id]);
	if (obj && bytes == obj->size)
		memcpy(obj->buffer, p + 8, bytes);
}

/* The SCP serializes pool notifications. Snapshot each DRAM slot before
 * parsing it and check its sequence again in case the producer wrapped.
 */
static int notify(struct notifier_block *nb, unsigned long len, void *packet)
{
	u8 slot[512];
	u16 target, n;

	if (len < 8 || len > 40)
		return NOTIFY_DONE;
	target = get_unaligned_le16(packet + 4);
	n = min_t(u16, target - cursor, 8);
	cursor = target - n;
	while (n--) {
		int i;

		++cursor;
		for (i = 0; i < 8; ++i) {
			void __iomem *src = debug + sizeof(slot) * i;

			if (readw(src + 4) != cursor)
				continue;
			memcpy_fromio(slot, src, sizeof(slot));
			if (get_unaligned_le16(slot + 4) != cursor || readw(src + 4) != cursor)
				continue;
			consume(slot, sizeof(slot));
			break;
		}
		if (i == 8 && cursor == target)
			consume(packet, len);
	}
	return NOTIFY_OK;
}
static struct notifier_block receiver = { .notifier_call = notify };

static int el_open(struct inode *inode, struct file *file)
{
	struct reader *r = container_of(file->private_data, struct reader, misc);
	/* The second u64 is an AP-only pointer in the vendor struct. */
	struct {
		__le64 phys, unused, bytes;
		__le32 reserved, pad;
	} desc = { cpu_to_le64(debug_phys), 0, cpu_to_le64(debug_size), cpu_to_le32(1), 0 };
	int ret;

	scoped_guard(spinlock_irqsave, &r->lock) {
		if (r->open)
			return -EBUSY;
		kfifo_reset(&r->queue);
		r->cancel = false;
		r->open = true;
	}
	file->private_data = r;
	ret = elliptic_data_write(ELLIPTIC_INIT_DEBUG_SEGMENT, (char *)&desc, sizeof(desc));
	if (ret) {
		guard(spinlock_irqsave)(&r->lock);
		r->open = false;
	}
	return ret;
}

static int el_release(struct inode *inode, struct file *file)
{
	struct reader *r = file->private_data;

	guard(spinlock_irqsave)(&r->lock);
	r->open = false;
	return 0;
}

static bool ready(struct reader *r)
{
	guard(spinlock_irqsave)(&r->lock);
	return r->cancel || !kfifo_is_empty(&r->queue);
}

static ssize_t el_read(struct file *file, char __user *buf, size_t len, loff_t *off)
{
	struct reader *r = file->private_data;
	struct frame frame;
	int ret;

	if (len < sizeof(frame))
		return -EMSGSIZE;
	for (;;) {
		bool got;

		scoped_guard(spinlock_irqsave, &r->lock) {
			if (r->cancel) {
				r->cancel = false;
				return 0;
			}
			got = kfifo_get(&r->queue, &frame);
		}
		if (got)
			return copy_to_user(buf, &frame, sizeof(frame)) ? -EFAULT : sizeof(frame);
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(r->wait, ready(r));
		if (ret)
			return ret;
	}
}

static ssize_t el_write(struct file *file, const char __user *buf, size_t len, loff_t *off)
{
	char data[32];
	int ret;

	if (len > sizeof(data))
		return -EMSGSIZE;
	if (copy_from_user(data, buf, len))
		return -EFAULT;
	ret = elliptic_data_write(ELLIPTIC_ULTRASOUND_SET_PARAMS, data, len);
	return ret ? ret : (ssize_t)len;
}

static long el_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct reader *r = file->private_data;

	if (cmd != IOCTL_ELLIPTIC_DATA_IO_CANCEL)
		return -ENOTTY;
	scoped_guard(spinlock_irqsave, &r->lock)
		r->cancel = true;
	wake_up_interruptible(&r->wait);
	return 0;
}

static __poll_t el_poll(struct file *file, poll_table *wait)
{
	struct reader *r = file->private_data;

	poll_wait(file, &r->wait, wait);
	return ready(r) ? EPOLLIN | EPOLLRDNORM : 0;
}

static const struct file_operations ops = {
	.owner = THIS_MODULE,
	.open = el_open, .release = el_release,
	.read = el_read, .write = el_write, .poll = el_poll,
	.unlocked_ioctl = el_ioctl, .compat_ioctl = el_ioctl,
};

int elliptic_init(void)
{
	int i, ret = chopin_scp_audio_region(true, &debug_phys, &debug_size);

	if (ret || debug_size != 0x8000)
		return ret ?: -EINVAL;
	debug = ioremap_wc(debug_phys, debug_size);
	if (!debug)
		return -ENOMEM;
	for (i = 0; i < ARRAY_SIZE(readers); ++i) {
		struct reader *r = &readers[i];

		spin_lock_init(&r->lock);
		init_waitqueue_head(&r->wait);
		INIT_KFIFO(r->queue);
		r->misc.name = i ? "elliptic1" : "elliptic0";
		r->misc.minor = MISC_DYNAMIC_MINOR;
		r->misc.fops = &ops;
		ret = misc_register(&r->misc);
		if (ret)
			goto fail;
	}
	ret = chopin_scp_audio_register(&receiver);
	if (!ret)
		return 0;
fail:
	while (i--)
		misc_deregister(&readers[i].misc);
	iounmap(debug);
	return ret;
}

void elliptic_exit(void)
{
	chopin_scp_audio_unregister(&receiver);
	misc_deregister(&readers[1].misc);
	misc_deregister(&readers[0].misc);
	iounmap(debug);
}
