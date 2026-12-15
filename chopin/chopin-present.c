// SPDX-License-Identifier: GPL-2.0-only
/* K10A: one video-mode DSI link, two OVL-2L engines, one RDMA0 EOF. */
#include <linux/device.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>
#include "chopin-present.h"

#define POOL		0x78d20000U
#define PRIMARY		0x7a10c000U
#define ADDRESS		0xf40
#define ST_FME		BIT(2)
#define LINE_IN		0x124
#define LINE_OUT	0x12c
#define HALF		(K10A_WIDTH * 2)
#define NO_SLOT		K10A_COUNT

/* The LK page stays exclusively owned by simplefb. */
static const u32 pages[] = { POOL, POOL + K10A_BYTES, PRIMARY + K10A_BYTES, PRIMARY };

struct display {
	void __iomem *spm, *infra, *mm, *dsi, *mutex;
	void __iomem *ovl[2], *rd[2], *larb[2];
	void __iomem *area[K10A_COUNT + 1];
	struct class *class;
	struct device *dev;
	int major, irq;
	spinlock_t lock;
	wait_queue_head_t wait;
	atomic_t writer;
	struct k10a_pulse pulse;
	u32 original_inten, front, pending, acquired, ticket, idle;
	u32 acquired_count, queued, replaced, flipped, skipped, verified, waits, expired;
	u32 bad, failures, stale, fast, dsi_status, old_hfp;
	u32 line[2], input[2], safe, state[8], unmapped, min_line[2];
	u64 first_ns, dt_min, dt_max, dt_sum, max_delay;
	u32 intervals, gaps, starts;
	u32 target_hz, active_hz, measured_ns, commands, rollbacks;
	int mode_result;
	bool active, stopped, available, halt_at_eof, parked;
	bool to_primary, qualified;
	u32 check[3][2], work[4], readout, known, other, dark, base_ok, wrong;
	u32 reference, calibration, calib_variation, reference_points, primary_restored;
	u32 sample[24], seen[2], variance, shifts, levels, common, phase;
	u32 windows[2], window_timeouts;
	bool ready;
	int test_result;
};

static struct display k10a;

static bool live(struct display *d)
{
	if (!(readl(d->spm + 0x16c) & readl(d->spm + 0x170) & BIT(20)) ||
	    (readl(d->spm + 0x350) & 0x111f) != 0xd ||
	    (readl(d->infra + 0x220) & BIT(6)) ||
	    (readl(d->infra + 0x2d0) & 0x0f33d7c3) ||
	    (readl(d->infra + 0xbb4) & BIT(21)) ||
	    (readl(d->infra + 0x2ec) & 0x0f33d7c3) == 0x0f33d7c3)
		return false;
	return !(readl(d->mm + 0x100) & (BIT(30) | BIT(16) | BIT(17) | BIT(19) |
					 BIT(20) | BIT(2))) &&
	       !(readl(d->mm + 0x110) & (BIT(8) | BIT(9) | BIT(12))) &&
	       !(readl(d->mm + 0x1a0) & 1);
}

static bool matches(struct display *d, u32 slot)
{
	return slot <= NO_SLOT && readl(d->ovl[0] + ADDRESS) == pages[slot] &&
	       readl(d->ovl[1] + ADDRESS) == pages[slot] + HALF;
}

static bool geometry(struct display *d)
{
	int i;

	if (!live(d) || !(readl(d->dsi) & 1) || (readl(d->dsi + 0x14) & 3) != 1 ||
	    (readl(d->dsi + 0x1c) & 0x7fff) != K10A_WIDTH ||
	    (readl(d->dsi + 0x2c) & 0x7fff) != K10A_HEIGHT ||
	    !(readl(d->mutex + 0x20) & 1) || readl(d->mutex + 0x2c) != 0x41)
		return false;
	for (i = 0; i < 2; i++) {
		void __iomem *p = d->ovl[i];

		if (!(readl(p + 0xc) & 1) || (readl(p + 0x2c) & 3) != 1 ||
		    readl(p + 0x38) != ((K10A_HEIGHT << 16) | (K10A_WIDTH / 2)) ||
		    (readl(p + 0x44) & 0xffff) != K10A_STRIDE ||
		    (readl(d->rd[i] + 0x10) & 3) != 1 ||
		    (readl(d->larb[i] + 0x380 + 6 * 4) & 0xff01))
			return false;
	}
	return matches(d, d->front);
}

static void quiesce(struct display *d)
{
	writel(0, d->rd[0]);
	readl(d->rd[0]);
	d->active = false;
}

static bool arm(struct display *d)
{
	if (d->stopped || !d->available)
		return false;
	if (!d->active) {
		if (!geometry(d))
			return false;
		/* Drop an old EOF only. Preserve underflow and error latches. */
		writel(~(u32)ST_FME, d->rd[0] + 4);
		d->starts++;
		d->active = true;
		d->first_ns = 0;
		writel(ST_FME, d->rd[0]);
	}
	d->idle = 0;
	return true;
}

static void measure(struct display *d, u64 now)
{
	u64 delta;

	if (d->first_ns) {
		delta = now - d->pulse.monotonic_ns;
		if (delta >= 6000000 && delta <= 20000000) {
			if (!d->dt_min || d->dt_min > delta)
				d->dt_min = delta;
			d->dt_max = max(d->dt_max, delta);
			d->dt_sum += delta;
			d->intervals++;
		} else if (delta < 5000000) {
			d->fast++;
		} else {
			d->gaps++;
		}
	} else {
		d->first_ns = now;
	}
	d->pulse.monotonic_ns = now;
	d->pulse.sequence++;
}

static irqreturn_t frame_end(int irq, void *data)
{
	struct display *d = data;
	u64 now = ktime_get_ns();
	u32 f, v, next;
	bool valid;
	int i;

	guard(spinlock_irqsave)(&d->lock);
	if (unlikely(!live(d))) {
		d->stopped = true;
		d->failures++;
		disable_irq_nosync(irq);
		wake_up_all(&d->wait);
		return IRQ_HANDLED;
	}
	f = readl(d->rd[0] + 4);
	if (!(f & ST_FME)) {
		if (++d->stale > d->starts + 32) {
			quiesce(d);
			d->stopped = true;
		}
		return IRQ_HANDLED;
	}
	writel(~(u32)ST_FME, d->rd[0] + 4);
	if (!d->active || d->stopped)
		return IRQ_HANDLED;
	measure(d, now);
	valid = !(f & 0x18) && !(readl(d->rd[1] + 4) & 0x18);
	d->dsi_status |= readl(d->dsi + 0xc) & (BIT(12) | BIT(14));
	v = readl(d->dsi + 0x164) & 0xff;
	if (is_power_of_2(v))
		d->state[__ffs(v)]++;
	else
		d->unmapped++;
	for (i = 0; i < 2; i++) {
		u32 line;

		/* The right path can be one line behind the left EOF. */
		if (readl_poll_timeout_atomic(d->rd[i] + LINE_OUT, line,
					      line == K10A_HEIGHT, 0, 9))
			valid = false;
		d->line[i] = line;
		d->input[i] = readl(d->rd[i] + LINE_IN);
		d->min_line[i] = min(d->min_line[i], d->line[i]);
		if (d->input[i] != K10A_HEIGHT)
			valid = false;
	}
	if (!matches(d, d->front) || d->fast > 8) {
		d->bad++;
		d->stopped = true;
		quiesce(d);
		goto wake;
	}
	if (d->front < NO_SLOT)
		d->verified++;
	/* 0x164 is the horizontal packet generator state. HSA, HBP, active
	 * data and HFP can all occur during vertical blanking. RDMA EOF and
	 * the two complete input/output line counts locate the frame edge.
	 */
	valid = valid && is_power_of_2(v) && v != BIT(0);
	if (valid)
		d->safe++;
	if (valid && d->halt_at_eof && ktime_get_ns() - now < 60000) {
		quiesce(d);
		d->halt_at_eof = false;
		writel(0, d->dsi + 0x14);
		writel(0, d->dsi);
		d->parked = true;
		goto wake;
	}
	next = d->to_primary ? NO_SLOT : d->pending;
	if (d->to_primary || next != NO_SLOT) {
		if (valid && next <= NO_SLOT &&
		    next != d->front && ktime_get_ns() - now < 80000) {
			/* The outputs have both finished. Write the two fixed bases
			 * back to back before the next start-of-frame.
			 */
			writel_relaxed(pages[next], d->ovl[0] + ADDRESS);
			writel_relaxed(pages[next] + HALF, d->ovl[1] + ADDRESS);
			wmb();
			if (unlikely(!matches(d, next))) {
				d->failures++;
				d->stopped = true;
				quiesce(d);
				goto wake;
			}
			d->max_delay = max(d->max_delay, ktime_get_ns() - now);
			d->pending = NO_SLOT;
			d->to_primary = false;
			d->front = next;
			d->flipped++;
			d->idle = 0;
		} else {
			d->skipped++;
		}
	}
	if (++d->idle >= 12)
		quiesce(d);
wake:
	wake_up_all(&d->wait);
	return IRQ_HANDLED;
}

static int present_open(struct inode *inode, struct file *file)
{
	struct display *d = &k10a;

	if (!READ_ONCE(d->available) || !READ_ONCE(d->ready) || READ_ONCE(d->stopped))
		return -ENODEV;
	if (!d->qualified && (file->f_mode & FMODE_WRITE))
		return -EOPNOTSUPP;
	if ((file->f_mode & FMODE_WRITE) && atomic_cmpxchg(&d->writer, 0, 1))
		return -EBUSY;
	file->private_data = d;
	return nonseekable_open(inode, file);
}

static int present_close(struct inode *inode, struct file *file)
{
	struct display *d = file->private_data;

	if (file->f_mode & FMODE_WRITE) {
		guard(spinlock_irqsave)(&d->lock);
		d->acquired = NO_SLOT;
		d->pending = NO_SLOT;
		atomic_set(&d->writer, 0);
	}
	return 0;
}

static int present_map(struct file *file, struct vm_area_struct *vma)
{
	unsigned long offset = vma->vm_pgoff;
	unsigned long stride = K10A_BYTES / PAGE_SIZE;

	if (!(file->f_mode & FMODE_WRITE) || !(vma->vm_flags & VM_SHARED) ||
	    (vma->vm_flags & VM_EXEC) || vma->vm_end - vma->vm_start != K10A_BYTES ||
	    offset >= K10A_COUNT * stride || offset % stride)
		return -EINVAL;
	vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
	/* Only the fourth slot is noncontiguous. The mmap offset is already
	 * accounted for by vm_iomap_memory. Slot 2 of the physical pool is fb0.
	 */
	return vm_iomap_memory(vma, offset == 2 * stride ? POOL + K10A_BYTES : POOL,
			       K10A_COUNT * K10A_BYTES);
}

static long wait_pulse(struct display *d, void __user *arg)
{
	struct k10a_pulse p;
	long ret;

	scoped_guard(spinlock_irqsave, &d->lock) {
		if (!arm(d))
			return -EIO;
		p = d->pulse;
		d->waits++;
	}
	ret = wait_event_interruptible_timeout(d->wait,
		READ_ONCE(d->pulse.sequence) != p.sequence || READ_ONCE(d->stopped),
		msecs_to_jiffies(54));
	if (ret < 0)
		return ret;
	scoped_guard(spinlock_irqsave, &d->lock) {
		if (d->stopped)
			return -EIO;
		if (p.sequence == d->pulse.sequence) {
			d->expired++;
			return -ETIMEDOUT;
		}
		p = d->pulse;
	}
	return copy_to_user(arg, &p, sizeof(p)) ? -EFAULT : 0;
}

/* If direct layer flips cannot be verified, keep fb0. Write the upper
 * half after both receivers have consumed it, then the lower half after
 * both have advanced to the next frame. Return the conservative deadline
 * before either reader reaches the first row of the destination region.
 */
static long scan_window(struct display *d, void __user *arg)
{
	struct k10a_window req;
	u64 end;
	u32 floor, period, target;

	if (d->qualified || !d->active_hz || d->front != NO_SLOT)
		return -EOPNOTSUPP;
	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (req.lower > 1)
		return -EINVAL;
	floor = req.lower ? 16 : 1232;
	target = req.lower ? 1140 : 2400;
	period = d->measured_ns;
	if (period < 7600000 || period > 17500000)
		return -ERANGE;
	end = ktime_get_ns() + period * 2;
	do {
		u32 a, b, lo, hi, seq, lines, nap;
		u64 now;

		scoped_guard(spinlock_irqsave, &d->lock) {
			if (!live(d) || !arm(d) || !matches(d, NO_SLOT))
				return -EIO;
			seq = d->pulse.sequence;
			now = ktime_get_ns();
			a = readl(d->rd[0] + LINE_IN);
			b = readl(d->rd[1] + LINE_IN);
			lo = min(a, b);
			hi = max(a, b);
			if (hi > K10A_HEIGHT)
				return -EIO;
			if (lo >= floor && hi <= floor + 248 &&
			    (!req.lower || seq != req.sequence)) {
				req.sequence = seq;
				req.cutoff_ns = now + div_u64((u64)(target - hi) * period, 2474);
				d->windows[req.lower]++;
			} else {
				req.cutoff_ns = 0;
			}
		}
		if (req.cutoff_ns)
			return copy_to_user(arg, &req, sizeof(req)) ? -EFAULT : 0;
		lines = lo < floor ? floor - lo : 2474 + floor - lo;
		nap = div_u64((u64)lines * period, 2474000);
		nap = clamp_t(u32, nap, 60, 5000);
		usleep_range(nap - 30, nap + 60);
	} while (ktime_get_ns() < end);
	scoped_guard(spinlock_irqsave, &d->lock)
		d->window_timeouts++;
	return -ETIMEDOUT;
}

static long present_ioctl(struct file *file, unsigned int cmd, unsigned long value)
{
	struct display *d = file->private_data;
	void __user *arg = (void __user *)value;
	struct k10a_buffer item;
	u32 i;

	if (cmd == K10A_CAPS) {
		struct k10a_caps caps = { K10A_VERSION, READ_ONCE(d->pulse.period_ns),
					  K10A_STRIDE, K10A_COUNT };

		if (!d->qualified)
			caps.pages = 0;
		if (READ_ONCE(d->safe) < 4 || READ_ONCE(d->stopped))
			return -EAGAIN;
		return copy_to_user(arg, &caps, sizeof(caps)) ? -EFAULT : 0;
	}
	if (cmd == K10A_VSYNC)
		return wait_pulse(d, arg);
	if (cmd == K10A_WINDOW)
		return scan_window(d, arg);
	if (!(file->f_mode & FMODE_WRITE))
		return -EBADF;
	if (cmd == K10A_ACQUIRE) {
		scoped_guard(spinlock_irqsave, &d->lock) {
			if (d->stopped)
				return -ENODEV;
			if (d->acquired != NO_SLOT)
				return -EBUSY;
			for (i = 0; i < K10A_COUNT; i++)
				if (i != d->pending && i != d->front)
					break;
			if (i == K10A_COUNT)
				return -EAGAIN;
			item.slot = d->acquired = i;
			item.ticket = ++d->ticket;
			d->acquired_count++;
		}
		if (copy_to_user(arg, &item, sizeof(item))) {
			guard(spinlock_irqsave)(&d->lock);
			if (d->ticket == item.ticket)
				d->acquired = NO_SLOT;
			return -EFAULT;
		}
		return 0;
	}
	if (cmd != K10A_SUBMIT && cmd != K10A_DISCARD)
		return -ENOTTY;
	if (copy_from_user(&item, arg, sizeof(item)))
		return -EFAULT;
	/* Complete write-combined stores before making this buffer visible. */
	wmb();
	guard(spinlock_irqsave)(&d->lock);
	if (item.slot >= K10A_COUNT || d->acquired != item.slot || d->ticket != item.ticket ||
	    d->front == item.slot || d->pending == item.slot)
		return -EINVAL;
	d->acquired = NO_SLOT;
	if (cmd == K10A_DISCARD)
		return 0;
	if (!arm(d))
		return -EIO;
	if (d->pending != NO_SLOT)
		d->replaced++;
	d->pending = item.slot;
	d->queued++;
	return 0;
}

static const struct file_operations present_ops = {
	.owner = THIS_MODULE,
	.open = present_open,
	.release = present_close,
	.mmap = present_map,
	.unlocked_ioctl = present_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

/* Check the actual OVL data path before exposing any page to Android.
 * Each page has four horizontal stripes, split into left and right. Only
 * count matches against the 24 fixed shades. Never export any pixel values
 * or sample the OVL data bus outside this pre-compositor test.
 */
static u32 test_index(u32 slot, u32 phase, u32 stripe, u32 pipe)
{
	u32 first = slot == NO_SLOT ? 0 : (slot + phase) % 3 * 8;

	return first + stripe * 2 + pipe;
}

static int paint(struct display *d, u32 slot)
{
	u32 j, side, x, y;
	u32 span = slot == NO_SLOT ? 200 : 600;
	u32 *row;

	if (d->front == slot || d->qualified)
		return -EBUSY;
	row = kmalloc(K10A_STRIDE, GFP_KERNEL);
	if (!row)
		return -ENOMEM;
	for (j = 0; j < K10A_HEIGHT / span; j++) {
		for (x = 0; x < K10A_STRIDE / 4; x++)
			row[x] = k10a_test_color(test_index(slot, d->phase, j, x >= K10A_WIDTH / 2));
		for (y = j * span; y < (j + 1) * span; y++)
			memcpy_toio(d->area[slot] + y * K10A_STRIDE, row, K10A_STRIDE);
	}
	kfree(row);
	wmb();
	for (j = 0; j < K10A_HEIGHT / span; j++)
		for (side = 0; side < 2; side++) {
			u32 offset = (j * span + span / 2) * K10A_STRIDE + side * HALF;

			if (readl(d->area[slot] + offset) !=
			    k10a_test_color(test_index(slot, d->phase, j, side)))
				return -EIO;
			if (slot == NO_SLOT)
				d->reference_points++;
			else
				d->base_ok++;
		}
	return 0;
}

static int boot_page(struct display *d, u32 slot)
{
	u32 seq;

	scoped_guard(spinlock_irqsave, &d->lock) {
		if (!arm(d) || d->qualified || slot > NO_SLOT)
			return -EIO;
		if (d->front == slot) {
			d->pending = NO_SLOT;
			return 0;
		}
		d->to_primary = slot == NO_SLOT;
		d->pending = slot;
	}
	if (!wait_event_timeout(d->wait, READ_ONCE(d->front) == slot || READ_ONCE(d->stopped),
				msecs_to_jiffies(110)) || READ_ONCE(d->stopped))
		return -ETIMEDOUT;
	seq = READ_ONCE(d->pulse.sequence);
	return wait_event_timeout(d->wait, READ_ONCE(d->pulse.sequence) - seq >= 2,
				  msecs_to_jiffies(85)) ? 0 : -ETIMEDOUT;
}

/* First measure the handed-off LK page. Compare the entire 24-bit OVL bus
 * against that reference on both passes. A single 8-bit component is not
 * evidence for the channel order of the remaining bits.
 */
static void observe_primary(struct display *d, u32 pixel, u32 index)
{
	u32 color = k10a_test_color(index);
	u32 offsets = 0;
	int bit, c;

	if (!(d->reference & BIT(index)))
		d->sample[index] = pixel;
	d->reference |= BIT(index);
	d->calib_variation |= d->sample[index] ^ pixel;
	d->calibration++;
	for (bit = 0; bit <= 16; ++bit)
		for (c = 0; c < 24; c += 8)
			if (((pixel >> bit) & 0xff) == ((color >> c) & 0xff))
				offsets |= BIT(bit);
	d->shifts &= offsets;
}

static int check_output(struct display *d, u32 slot)
{
	u32 seq = READ_ONCE(d->pulse.sequence);
	ktime_t deadline = ktime_add_ms(ktime_get(), 95);
	u32 span = slot == NO_SLOT ? 200 : 600;
	int side;

	if (!geometry(d) || d->front != slot)
		return -EIO;
	/* Bit 20 selects the working register read port, independently of
	 * the programmed shadow values. Do not change shadow bypass.
	 */
	for (side = 0; side < 2; ++side) {
		void __iomem *ovl = d->ovl[side];
		u32 old = readl(ovl + 0xc);

		if (old != 1)
			return -ENODEV;
		writel(old | BIT(20), ovl + 0xc);
		if (readl(ovl + ADDRESS) == pages[slot] + side * HALF)
			d->work[slot] |= BIT(side);
		writel(old, ovl + 0xc);
		readl(ovl + 0xc);
	}
	do {
		if (!live(d) || READ_ONCE(d->stopped))
			return -EIO;
		for (side = 0; side < 2; ++side) {
			u32 line = readl(d->rd[side] + LINE_IN);
			u32 flags = readl(d->ovl[side] + 0x24c);
			u32 shade = (flags >> 4) & 0xffffff;
			u32 stripe = line / span;
			u32 index;

			if (!(flags & BIT(29)) || line >= K10A_HEIGHT ||
			    line % span < span / 3 || line % span > 2 * span / 3)
				continue;
			index = test_index(slot, d->phase, stripe, side);
			if (slot == NO_SLOT) {
				observe_primary(d, shade, index);
				continue;
			}
			d->readout++;
			d->seen[d->phase] |= BIT(index);
			d->variance |= d->sample[index] ^ shade;
			if (shade == d->sample[index]) {
				d->known++;
				d->check[slot][side] |= BIT(stripe);
			} else if (!shade) {
				d->dark++;
			} else if (shade == d->sample[index ^ 1]) {
				d->wrong++;
			} else {
				d->other++;
			}
		}
		usleep_range(65, 120);
	} while (READ_ONCE(d->pulse.sequence) - seq < 4 && ktime_before(ktime_get(), deadline));
	return d->work[slot] == 3 ? 0 : -ENODATA;
}

static int exercise_pages(struct display *d)
{
	int i, first = 0;

	for (i = 0; i < K10A_COUNT; ++i) {
		int rc = paint(d, i);

		if (rc)
			return rc;
	}
	for (i = 0; i < K10A_COUNT; ++i) {
		int rc = boot_page(d, i);

		if (rc) {
			first = rc;
			break;
		}
		rc = check_output(d, i);
		if (rc && !first)
			first = rc;
	}
	if (boot_page(d, NO_SLOT) || !matches(d, NO_SLOT))
		return -EIO;
	return first;
}

static int calibrate(struct display *d)
{
	void *saved;
	int rc;

	/* Keep the boot logo intact. Change the reference page only when
	 * another buffer is being read. No Android client can open the device.
	 */
	saved = vzalloc(K10A_BYTES);
	if (!saved)
		return -ENOMEM;
	memcpy_fromio(saved, d->area[NO_SLOT], K10A_BYTES);
	rc = paint(d, 0);
	if (!rc)
		rc = boot_page(d, 0);
	if (!rc)
		rc = paint(d, NO_SLOT);
	if (!rc)
		rc = boot_page(d, NO_SLOT);
	if (!rc)
		rc = check_output(d, NO_SLOT);
	if (d->front == NO_SLOT && boot_page(d, 0))
		rc = -ETIMEDOUT;
	memcpy_toio(d->area[NO_SLOT], saved, K10A_BYTES);
	wmb();
	memzero_explicit(saved, K10A_BYTES);
	vfree(saved);
	if (boot_page(d, NO_SLOT) || !matches(d, NO_SLOT))
		return -EIO;
	d->primary_restored = 1;
	return rc ?: (d->reference == GENMASK(23, 0) && !d->calib_variation ? 0 : -ENODATA);
}

static int validate_pages(struct display *d)
{
	int i, j, rc;

	d->shifts = GENMASK(16, 0);
	rc = calibrate(d);
	if (rc)
		goto done;
	for (d->phase = 0; d->phase < 2; ++d->phase) {
		rc = exercise_pages(d);
		if (rc)
			goto done;
	}
	d->common = d->seen[0] & d->seen[1];
	for (i = 0; i < 24; ++i) {
		if (!(d->common & BIT(i)))
			continue;
		for (j = 0; j < i; ++j)
			if ((d->common & BIT(j)) &&
			    !((d->sample[i] ^ d->sample[j]) & ~d->variance))
				break;
		if (j == i)
			d->levels++;
	}
	rc = d->levels == 24 && d->known == d->readout && !d->variance &&
	     d->base_ok == 56 && d->reference_points == 24 ? 0 : -EILSEQ;
done:
	memzero_explicit(d->sample, sizeof(d->sample));
	return rc;
}

/* The CSOT K10A panel uses the same D-PHY 834 Mb/s setting and the same
 * VSA, VBP, VFP, HSA and HBP for these three modes. Keep the handed-off
 * DSC, PHY, clocks, bias, brightness and frame addresses untouched.
 */
struct k10a_mode {
	u32 hz, hfp, code, ns;
};

static const struct k10a_mode panel_modes[] = {
	{ 60, 1440, 0x22, 16666667 },
	{ 90,  512, 0x21, 11111111 },
	{ 120,  48, 0x20,  8333333 },
};

static bool locked_timing(struct display *d, u32 hfp)
{
	void __iomem *p = d->dsi;
	u32 start;

	if (!geometry(d))
		return false;
	start = readl(p);
	return (start == 1 || start == 0x10001) && readl(p + 0x10) == 0x1000000 &&
	       readl(p + 0x14) == 1 && readl(p + 0x20) == 2 &&
	       readl(p + 0x24) == 18 && readl(p + 0x28) == 54 &&
	       readl(p + 0x50) == 20 && readl(p + 0x54) == 16 &&
	       readl(p + 0x58) == hfp && (readl(p + 0x104) & 1) &&
	       (readl(p + 0xc) & 0x80005000) == BIT(31);
}

static int measure_timing(struct display *d, const struct k10a_mode *mode)
{
	u64 sum;
	u32 seq, intervals, valid, period;
	long ret;

	scoped_guard(spinlock_irqsave, &d->lock) {
		if (!arm(d))
			return -EIO;
		seq = d->pulse.sequence;
		intervals = d->intervals;
		valid = d->safe;
		sum = d->dt_sum;
	}
	ret = wait_event_timeout(d->wait, READ_ONCE(d->pulse.sequence) - seq >= 9 ||
				 READ_ONCE(d->stopped), msecs_to_jiffies(235));
	guard(spinlock_irqsave)(&d->lock);
	if (!ret || d->stopped || d->intervals - intervals < 7 || d->safe - valid < 6)
		return -ETIMEDOUT;
	period = div_u64(d->dt_sum - sum, d->intervals - intervals);
	d->measured_ns = period;
	if (period < mode->ns * 95 / 100 || period > mode->ns * 105 / 100 ||
	    !locked_timing(d, mode->hfp))
		return -ERANGE;
	d->pulse.period_ns = mode->ns;
	d->active_hz = mode->hz;
	return 0;
}

static int pause_link(struct display *d)
{
	scoped_guard(spinlock_irqsave, &d->lock) {
		if (!arm(d))
			return -EIO;
		d->halt_at_eof = true;
	}
	wait_event_timeout(d->wait, READ_ONCE(d->parked) || READ_ONCE(d->stopped),
			   msecs_to_jiffies(100));
	guard(spinlock_irqsave)(&d->lock);
	d->halt_at_eof = false;
	return d->parked ? 0 : -ETIMEDOUT;
}

static int dcs_rate(struct display *d, const struct k10a_mode *mode)
{
	/* Exact three DCS short writes from panel-k10a-42-02-0b-dsc-vdo.
	 * MT6885 DSI CMDQ0 is at 0x200. The low bytes select a one-parameter
	 * short packet (0x15), followed by command and parameter.
	 */
	const u32 seq[] = { 0x25ff1500, 0x01fb1500, (mode->code << 24) | 0x00181500 };
	void __iomem *p = d->dsi;
	u32 val, size;
	int i;

	if (!d->parked || !live(d) || readl(p + 0x14) || readl(p) ||
	    readl_poll_timeout(p + 0xc, val, !(val & BIT(31)), 10, 30000))
		return -ETIMEDOUT;
	size = readl(p + 0x60);
	writel(mode->hfp, p + 0x58);
	if (readl(p + 0x58) != mode->hfp)
		return -EIO;
	for (i = 0; i < ARRAY_SIZE(seq); i++) {
		if (!live(d) || (readl(p + 0xc) & BIT(31)))
			return -EBUSY;
		writel(~(u32)BIT(1), p + 0xc);
		writel(seq[i], p + 0x200);
		writel((size & ~0x3fU) | 1, p + 0x60);
		writel(0, p);
		writel(1, p);
		if (readl_poll_timeout(p + 0xc, val, (val & (BIT(31) | BIT(1))) == BIT(1),
				       2, 2500)) {
			writel(0, p);
			return -ETIMEDOUT;
		}
		writel(0, p);
		d->commands++;
	}
	return 0;
}

static void resume_link(struct display *d)
{
	guard(spinlock_irqsave)(&d->lock);
	if (!d->parked || !live(d))
		return;
	writel(0, d->dsi);
	writel(1, d->dsi + 0x14);
	writel(1, d->mutex + 0x20);
	writel(1, d->dsi);
	d->parked = false;
}

/* During probe no userspace fd, display producer or VSync reader exists.
 * Start in the LK mode. Advertise a higher mode only after measuring it.
 */
static int select_timing(struct display *d, const struct k10a_mode *to)
{
	const struct k10a_mode *base = &panel_modes[0];
	int ret;

	ret = measure_timing(d, base);
	if (ret || to == base)
		return ret;
	if (d->old_hfp != base->hfp || d->dsi_status ||
	    !locked_timing(d, base->hfp))
		return -ENODEV;
	ret = pause_link(d);
	if (ret)
		return ret;
	ret = dcs_rate(d, to);
	if (!ret) {
		resume_link(d);
		ret = measure_timing(d, to);
		if (!ret)
			return 0;
		if (pause_link(d))
			return -EIO;
	}
	d->rollbacks++;
	if (dcs_rate(d, base) && live(d))
		writel(base->hfp, d->dsi + 0x58);
	resume_link(d);
	if (measure_timing(d, base))
		return -EIO;
	return ret;
}

/* Diagnostics never expose framebuffer content, DMA addresses or an MMIO
 * interface. Sampling is passive and does not keep the panel IRQ running.
 */
static ssize_t stats_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct display *d = dev_get_drvdata(dev);
	int n, i;

	guard(spinlock_irqsave)(&d->lock);
	n = sysfs_emit(buf, "available=%d stopped=%d active=%d writer=%d front=%u pending=%u acquired=%u\n",
		       d->available, d->stopped, d->active, atomic_read(&d->writer),
		       d->front, d->pending, d->acquired);
	n += sysfs_emit_at(buf, n, "count=%u queued=%u replaced=%u flips=%u skipped=%u verified=%u bad=%u failures=%u deadline_ns=%llu\n",
			   d->acquired_count, d->queued, d->replaced, d->flipped, d->skipped,
			   d->verified, d->bad, d->failures, d->max_delay);
	n += sysfs_emit_at(buf, n, "irq=%u starts=%u waits=%u expired=%u fast=%u stale=%u gaps=%u intervals=%u sum_ns=%llu min_ns=%llu max_ns=%llu period_ns=%u\n",
			   d->pulse.sequence, d->starts, d->waits, d->expired, d->fast, d->stale,
			   d->gaps, d->intervals, d->dt_sum, d->dt_min, d->dt_max,
			   d->pulse.period_ns);
	n += sysfs_emit_at(buf, n, "safe=%u eof_out=%u,%u eof_in=%u,%u min_out=%u,%u state=%u,%u,%u,%u,%u,%u,%u,%u other=%u dsi_errors=%x\n",
			   d->safe, d->line[0], d->line[1], d->input[0], d->input[1],
			   d->min_line[0], d->min_line[1], d->state[0], d->state[1],
			   d->state[2], d->state[3], d->state[4], d->state[5],
			   d->state[6], d->state[7], d->unmapped, d->dsi_status);
	n += sysfs_emit_at(buf, n, "target_hz=%u active_hz=%u measured_ns=%u commands=%u rollbacks=%u mode_result=%d\n",
			   d->target_hz, d->active_hz, d->measured_ns, d->commands, d->rollbacks,
			   d->mode_result);
	n += sysfs_emit_at(buf, n, "qualified=%u test=%d memory=%u work=%x,%x,%x bands=%x,%x/%x,%x/%x,%x readout=%u known=%u wrong=%u dark=%u other=%u\n",
			   d->qualified, d->test_result, d->base_ok, d->work[0], d->work[1], d->work[2],
			   d->check[0][0], d->check[0][1], d->check[1][0], d->check[1][1],
			   d->check[2][0], d->check[2][1], d->readout, d->known, d->wrong,
			   d->dark, d->other);
	n += sysfs_emit_at(buf, n, "passes=%u both=%x distinct=%u varied_bits=%x component_offsets=%x\n",
			   d->phase, d->common, d->levels, d->variance, d->shifts);
	n += sysfs_emit_at(buf, n, "reference=%x samples=%u reference_points=%u variance=%x restored=%u\n",
			   d->reference, d->calibration, d->reference_points,
			   d->calib_variation, d->primary_restored);
	n += sysfs_emit_at(buf, n, "timing_ready=%u upper=%u lower=%u timeouts=%u\n",
			   d->ready, d->windows[0], d->windows[1], d->window_timeouts);
	if (!live(d))
		return n;
	n += sysfs_emit_at(buf, n, "dsi_start=%x mode=%x ctrl=%x flags=%x v=%u,%u,%u,%u h=%u,%u,%u lk_hfp=%u original_inten=%x\n",
			   readl(d->dsi), readl(d->dsi + 0x14), readl(d->dsi + 0x10),
			   readl(d->dsi + 0xc), readl(d->dsi + 0x20), readl(d->dsi + 0x24),
			   readl(d->dsi + 0x28), readl(d->dsi + 0x2c), readl(d->dsi + 0x50),
			   readl(d->dsi + 0x54), readl(d->dsi + 0x58), d->old_hfp, d->original_inten);
	for (i = 0; i < 2; ++i) {
		void __iomem *o = d->ovl[i];

		n += sysfs_emit_at(buf, n, "pipe=%u enabled=%x layers=%x format=%x stride=%u larb=%x rdma=%x err=%x ovlerr=%x matched=%u\n",
				   i, readl(o + 0xc), readl(o + 0x2c), readl(o + 0x30),
				   readl(o + 0x44) & 0xffff,
				   readl(d->larb[i] + 0x398) & 0xff01,
				   readl(d->rd[i] + 0x10), readl(d->rd[i] + 4) & 0x18,
				   readl(o + 8) & 0x2224, matches(d, d->front));
	}
	return n;
}
static DEVICE_ATTR_RO(stats);

static struct attribute *display_attrs[] = {
	&dev_attr_stats.attr,
	NULL
};

static const struct attribute_group display_group = {
	.attrs = display_attrs,
};

static int present_probe(struct platform_device *pdev)
{
	struct display *d = &k10a;
	struct device *dev = &pdev->dev;
	const struct k10a_mode *mode = NULL;
	int ret, i;

	BUILD_BUG_ON(POOL + 2 * K10A_BYTES != PRIMARY);
	BUILD_BUG_ON(4 * K10A_BYTES > 0x27e0000);
	if (PAGE_SIZE != 4096 || d->dev || !of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-swapchain") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-bootfb") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-corner-left") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-corner-right"))
		return -ENODEV;
	d->front = d->pending = d->acquired = NO_SLOT;
	d->target_hz = 60;
	of_property_read_u32(dev->of_node, "xiaomi,k10a-hz", &d->target_hz);
	for (i = 0; i < ARRAY_SIZE(panel_modes); ++i)
		if (d->target_hz == panel_modes[i].hz)
			mode = &panel_modes[i];
	if (!mode)
		return -EINVAL;
	d->min_line[0] = d->min_line[1] = K10A_HEIGHT;
	d->pulse.period_ns = 16666667;
	spin_lock_init(&d->lock);
	init_waitqueue_head(&d->wait);
	d->spm = devm_ioremap(dev, 0x10006000, SZ_4K);
	d->infra = devm_ioremap(dev, 0x10001000, SZ_4K);
	d->mm = devm_ioremap(dev, 0x14116000, SZ_4K);
	d->dsi = devm_ioremap(dev, 0x1400e000, SZ_4K);
	d->mutex = devm_ioremap(dev, 0x14117000, SZ_4K);
	if (!d->spm || !d->infra || !d->mm || !d->dsi || !d->mutex)
		return -ENOMEM;
	for (i = 0; i < 2; ++i) {
		d->ovl[i] = devm_ioremap(dev, 0x14001000 + i * SZ_1M, SZ_4K);
		d->rd[i] = devm_ioremap(dev, 0x14003000 + i * SZ_1M, SZ_4K);
		d->larb[i] = devm_ioremap(dev, 0x14119000 - i * SZ_4K, SZ_4K);
		if (!d->ovl[i] || !d->rd[i] || !d->larb[i])
			return -ENOMEM;
	}
	d->irq = platform_get_irq(pdev, 0);
	if (d->irq < 0)
		return d->irq;
	platform_set_drvdata(pdev, d);
	ret = devm_device_add_group(dev, &display_group);
	if (ret)
		return ret;
	if (!geometry(d)) {
		dev_warn(dev, "no matched dual K10A handoff, keeping fb0\n");
		return 0;
	}
	d->old_hfp = readl(d->dsi + 0x58);
	d->original_inten = readl(d->rd[0]);
	if (d->original_inten & ~0x3f)
		return -ENODEV;
	d->area[NO_SLOT] = devm_ioremap_wc(dev, PRIMARY, K10A_BYTES);
	if (!d->area[NO_SLOT])
		return -ENOMEM;
	for (i = 0; i < K10A_COUNT; i++) {
		void __iomem *p = devm_ioremap_wc(dev, pages[i], K10A_BYTES);

		if (!p)
			return -ENOMEM;
		d->area[i] = p;
		memset_io(p, 0, K10A_BYTES);
	}
	wmb();
	ret = devm_request_irq(dev, d->irq, frame_end, IRQF_NO_THREAD | IRQF_NO_AUTOEN,
			       "chopin-vblank", d);
	if (ret)
		return ret;
	d->major = register_chrdev(0, "chopin-present", &present_ops);
	if (d->major < 0)
		return d->major;
	d->class = class_create("chopin_display");
	if (IS_ERR(d->class)) {
		ret = PTR_ERR(d->class);
		goto fail_chrdev;
	}
	d->dev = device_create(d->class, dev, MKDEV(d->major, 0), d, "chopin-present");
	if (IS_ERR(d->dev)) {
		ret = PTR_ERR(d->dev);
		d->dev = NULL;
		class_destroy(d->class);
		goto fail_chrdev;
	}
	quiesce(d);
	enable_irq(d->irq);
	d->available = true;
	d->mode_result = measure_timing(d, &panel_modes[0]);
	d->test_result = d->mode_result ?: validate_pages(d);
	if (!d->test_result && mode != &panel_modes[0])
		d->mode_result = select_timing(d, mode);
	d->qualified = !d->test_result && d->active_hz && !d->stopped;
	d->ready = d->active_hz && !d->stopped && d->front == NO_SLOT &&
		   locked_timing(d, d->old_hfp == 1440 && d->active_hz == mode->hz ?
				    mode->hfp : d->old_hfp);
	dev_info(dev, "K10A output qualified=%d rc=%d memory=%u match=%u/%u\n",
		 d->qualified, d->test_result, d->base_ok, d->known, d->readout);
	dev_info(dev, "K10A requested=%u measured_ns=%u active=%u commands=%u result=%d\n",
		 d->target_hz, d->measured_ns, d->active_hz, d->commands, d->mode_result);
	dev_info(dev, "K10A three buffers ready, primary retained\n");
	return 0;
fail_chrdev:
	unregister_chrdev(d->major, "chopin-present");
	return ret;
}

static void present_shutdown(struct platform_device *pdev)
{
	struct display *d = platform_get_drvdata(pdev);

	if (!d || !d->available)
		return;
	scoped_guard(spinlock_irqsave, &d->lock) {
		d->stopped = true;
		if (live(d))
			quiesce(d);
	}
	disable_irq(d->irq);
	wake_up_all(&d->wait);
}

static const struct of_device_id present_ids[] = {
	{ .compatible = "xiaomi,chopin-k10a-present" },
	{}
};
MODULE_DEVICE_TABLE(of, present_ids);

static struct platform_driver present_driver = {
	.driver = {
		.name = "chopin-present",
		.of_match_table = present_ids,
		.suppress_bind_attrs = true,
	},
	.probe = present_probe,
	.shutdown = present_shutdown,
};

/* Permanently owned until reset, including if the compositor restarts. */
static int __init present_init(void)
{
	return platform_driver_register(&present_driver);
}
module_init(present_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("K10A LK split display scanout and RDMA timestamps");
