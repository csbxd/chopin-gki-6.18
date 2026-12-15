// SPDX-License-Identifier: GPL-2.0-only
/* K10A: one video-mode DSI link, two OVL-2L engines, one RDMA0 EOF. */
#include <linux/device.h>
#include <linux/chopin-disp-bus.h>
#include <linux/delay.h>
#include <linux/dma-fence.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/spinlock.h>
#include <linux/sync_file.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include "chopin-present.h"

#define PRIMARY		0x7a10c000U
#define ADDRESS		0xf40
#define ST_FME		BIT(2)
#define LINE_IN		0x124
#define LINE_OUT	0x12c
#define HALF		(K10A_WIDTH * 2)

struct scan_fence {
	struct dma_fence fence;
	spinlock_t lock;
};

struct scan_timeline {
	struct mutex mutex;
	bool claimed;
	u64 context, issued, completed;
	struct dma_fence *fifo[K10A_FENCE_DEPTH];
	u32 cancelled, full;
};

struct display {
	void __iomem *spm, *infra, *mm, *dsi, *mutex;
	void __iomem *ovl[2], *rd[2], *larb[2];
	struct class *class;
	struct device *dev;
	int major, irq;
	spinlock_t lock;
	wait_queue_head_t wait;
	struct k10a_pulse pulse;
	struct scan_timeline timeline;
	u32 original_inten, idle, verified, waits, expired;
	u32 bad, failures, stale, fast, dsi_status, old_hfp;
	u32 line[2], input[2], safe, state[8], unmapped, min_line[2];
	u64 first_ns, dt_min, dt_max, dt_sum;
	u32 intervals, gaps, starts;
	u32 target_hz, active_hz, measured_ns, commands, rollbacks;
	int mode_result;
	bool active, stopped, available, halt_at_eof, parked;
	u32 windows[2], window_timeouts;
	u32 bands[K10A_BANDS], missed, band_timeouts;
	bool ready;
};

static struct display k10a;

static bool isolated(struct display *d)
{
	u32 req = readl(d->infra + 0x2d0);
	u32 ack = readl(d->infra + 0x2ec);
	u32 aux, power, second;

	if (likely(!(req & 0xc000)))
		return chopin_disp_mm_blocked(req, ack);
	aux = readl(d->infra + 0xdc8);
	power = readl(d->spm + 0x330);
	second = readl(d->spm + 0x334);
	/* The IRQ may have raced the last ISP2 release. If the pair is
	 * gone, do not act on the primary register's previous sample.
	 */
	if ((aux & 0xbd7) != 0x300 || (power & 0x111f) != 0x1112 ||
	    ((req & 0x30000) && (second & 0x111f) != 0x1112)) {
		req = readl(d->infra + 0x2d0);
		ack = readl(d->infra + 0x2ec);
	}
	return chopin_disp_ipe_blocked(req, ack, aux, power, second);
}

static bool live(struct display *d)
{
	if (!(readl(d->spm + 0x16c) & readl(d->spm + 0x170) & BIT(20)) ||
	    (readl(d->spm + 0x350) & 0x111f) != 0xd ||
	    (readl(d->infra + 0x220) & BIT(6)) ||
	    (readl(d->infra + 0xbb4) & BIT(21)) ||
	    isolated(d))
		return false;
	return !(readl(d->mm + 0x100) & (BIT(30) | BIT(16) | BIT(17) | BIT(19) |
					 BIT(20) | BIT(2))) &&
	       !(readl(d->mm + 0x110) & (BIT(8) | BIT(9) | BIT(12))) &&
	       !(readl(d->mm + 0x1a0) & 1);
}

/* LK primary is the only supported physical scanout. Never change an
 * OVL address or format register, even temporarily during probe.
 */
static bool matches(struct display *d)
{
	return readl(d->ovl[0] + ADDRESS) == PRIMARY &&
	       readl(d->ovl[1] + ADDRESS) == PRIMARY + HALF;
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
	return matches(d);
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
	u32 f, v;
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
	if (!matches(d) || d->fast > 8) {
		d->bad++;
		d->stopped = true;
		quiesce(d);
		goto wake;
	}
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
	if (++d->idle >= 12)
		quiesce(d);
wake:
	wake_up_all(&d->wait);
	return IRQ_HANDLED;
}

static const char *scan_name(struct dma_fence *f)
{
	return "chopin-primary";
}

static const struct dma_fence_ops scan_ops = {
	.get_driver_name = scan_name,
	.get_timeline_name = scan_name,
};

/* The hardware producer returns a sync_file immediately. Its sole copy
 * worker signals in strict submission order after both screen regions have
 * been written. No active fence can be discarded or silently overwritten.
 */
static long new_frame(struct display *d, void __user *arg)
{
	struct scan_timeline *t = &d->timeline;
	struct k10a_frame out;
	struct scan_fence *f;
	struct sync_file *file;
	u64 seq;
	int fd;

	guard(mutex)(&t->mutex);
	if (READ_ONCE(d->stopped) || !t->claimed)
		return -ENODEV;
	if (t->issued - t->completed >= K10A_FENCE_DEPTH) {
		t->full++;
		return -EAGAIN;
	}
	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0)
		return fd;
	f = kzalloc(sizeof(*f), GFP_KERNEL);
	if (!f) {
		put_unused_fd(fd);
		return -ENOMEM;
	}
	seq = t->issued + 1;
	spin_lock_init(&f->lock);
	dma_fence_init(&f->fence, &scan_ops, &f->lock, t->context, seq);
	file = sync_file_create(&f->fence);
	out.id = seq;
	out.result = fd;
	if (!file || copy_to_user(arg, &out, sizeof(out))) {
		dma_fence_set_error(&f->fence, -ECANCELED);
		dma_fence_signal(&f->fence);
		if (file)
			fput(file->file);
		put_unused_fd(fd);
		dma_fence_put(&f->fence);
		return file ? -EFAULT : -ENOMEM;
	}
	t->fifo[t->issued++ % K10A_FENCE_DEPTH] = &f->fence;
	fd_install(fd, file->file);
	return 0;
}

static void retire(struct scan_timeline *t, int status)
{
	unsigned int index = t->completed % K10A_FENCE_DEPTH;
	struct dma_fence *f = t->fifo[index];

	t->fifo[index] = NULL;
	t->completed++;
	if (status) {
		dma_fence_set_error(f, status);
		t->cancelled++;
	}
	dma_fence_signal(f);
	dma_fence_put(f);
}

static long complete_frame(struct display *d, void __user *arg)
{
	struct scan_timeline *t = &d->timeline;
	struct k10a_frame in;

	if (copy_from_user(&in, arg, sizeof(in)))
		return -EFAULT;
	guard(mutex)(&t->mutex);
	if (!t->claimed || t->issued == t->completed ||
	    in.id != (u32)(t->completed + 1) || (in.result && in.result != -EIO))
		return -EINVAL;
	retire(t, in.result);
	return 0;
}

static int present_close(struct inode *inode, struct file *file)
{
	struct display *d = file->private_data;
	struct scan_timeline *t = &d->timeline;

	if (file->f_mode & FMODE_WRITE) {
		guard(mutex)(&t->mutex);
		while (t->completed != t->issued)
			retire(t, -ECANCELED);
		t->claimed = false;
	}
	return 0;
}

static int present_open(struct inode *inode, struct file *file)
{
	struct display *d = &k10a;

	if (!READ_ONCE(d->available) || !READ_ONCE(d->ready) || READ_ONCE(d->stopped))
		return -ENODEV;
	if (file->f_mode & FMODE_WRITE) {
		struct scan_timeline *t = &d->timeline;

		guard(mutex)(&t->mutex);
		if (t->claimed)
			return -EBUSY;
		t->claimed = true;
		t->context = dma_fence_context_alloc(1);
	}
	file->private_data = d;
	return nonseekable_open(inode, file);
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

/* Write the upper
 * half after both receivers have consumed it, then the lower half after
 * both have advanced to the next frame. Return the conservative deadline
 * before either reader reaches the first row of the destination region.
 */
static long scan_window(struct display *d, void __user *arg)
{
	struct k10a_window req;
	u64 end;
	u32 floor, period, target;

	if (!d->active_hz)
		return -EOPNOTSUPP;
	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (req.lower > 1)
		return -EINVAL;
	floor = req.lower ? 12 : 1220;
	target = req.lower ? 1140 : 2400;
	period = d->measured_ns;
	if (period < 7600000 || period > 17500000)
		return -ERANGE;
	end = ktime_get_ns() + period * 2;
	do {
		u32 a, b, lo, hi, seq, lines, nap;
		u64 now;

		scoped_guard(spinlock_irqsave, &d->lock) {
			if (!live(d) || !arm(d) || !matches(d))
				return -EIO;
			seq = d->pulse.sequence;
			now = ktime_get_ns();
			a = readl(d->rd[0] + LINE_IN);
			b = readl(d->rd[1] + LINE_IN);
			lo = min(a, b);
			hi = max(a, b);
			if (hi > K10A_HEIGHT)
				return -EIO;
			if (lo >= floor && hi <= floor + 360 &&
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
		nap = clamp_t(u32, nap, 60, 2800);
		usleep_range(nap - 30, nap + 60);
	} while (ktime_get_ns() < end);
	scoped_guard(spinlock_irqsave, &d->lock)
		d->window_timeouts++;
	return -ETIMEDOUT;
}

/* One complete frame is copied behind the two physical readers, in four
 * 600-line bands. The first band anchors the frame sequence. The remaining
 * bands stay in that same frame, including the wrap at the last EOF.
 * Keep a guard of 64 lines ahead of the returning reader. */
static long band_window(struct display *d, void __user *arg)
{
	struct k10a_band req;
	const u32 rows = K10A_HEIGHT / K10A_BANDS;
	const u32 total = K10A_HEIGHT + 2 + 18 + 54;
	u32 period, stop, start;
	u64 end;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (req.index >= K10A_BANDS || !d->active_hz)
		return -EINVAL;
	period = READ_ONCE(d->measured_ns);
	if (period < 7600000 || period > 17500000)
		return -ERANGE;
	start = req.index == K10A_BANDS - 1 ? K10A_HEIGHT : (req.index + 1) * rows + 28;
	stop = total + req.index * rows - 64;
	end = ktime_get_ns() + 2 * period;
	do {
		u32 lo, hi, a, b, seq, left, nap;
		u64 now;

		req.cutoff_ns = 0;
		scoped_guard(spinlock_irqsave, &d->lock) {
			if (!live(d) || !arm(d) || !matches(d))
				return -EIO;
			now = ktime_get_ns();
			seq = d->pulse.sequence;
			a = readl(d->rd[0] + LINE_IN);
			b = readl(d->rd[1] + LINE_IN);
			lo = min(a, b);
			hi = max(a, b);
			if (hi > K10A_HEIGHT)
				return -EIO;
			if (!req.index) {
				req.sequence = seq;
				/* The first request may choose the next frame. */
				if (hi > 1500)
					lo = hi = 0;
			} else if (seq - req.sequence == 1) {
				/* A latched 2400 just after EOF is the vertical
				 * porch of the frame which has finished. */
				if (lo > 2350 && now - d->pulse.monotonic_ns < period / 8) {
					lo = K10A_HEIGHT;
					hi = total;
				} else {
					lo += total;
					hi += total;
				}
			} else if (seq != req.sequence) {
				lo = hi = stop;
			}
			if (req.index && hi + 300 >= stop) {
				/* Delayed by at least a safe window. Never overwrite
				 * rows already being consumed in the new pass. */
				d->missed++;
				req.sequence = seq;
				lo = min(a, b);
				hi = max(a, b);
			}
			if (lo >= start && hi < stop &&
			    (req.index != K10A_BANDS - 1 || seq != req.sequence)) {
				req.cutoff_ns = now + div_u64((u64)(stop - hi) * period, total);
				d->bands[req.index]++;
			}
		}
		if (req.cutoff_ns)
			return copy_to_user(arg, &req, sizeof(req)) ? -EFAULT : 0;
		left = lo < start ? start - lo : 1;
		nap = div_u64((u64)left * period, total * 1000);
		nap = clamp_t(u32, nap, 55, 1700);
		usleep_range(nap - 30, nap + 40);
	} while (ktime_get_ns() < end);
	scoped_guard(spinlock_irqsave, &d->lock)
		d->band_timeouts++;
	return -ETIMEDOUT;
}

static long present_ioctl(struct file *file, unsigned int cmd, unsigned long value)
{
	struct display *d = file->private_data;
	void __user *arg = (void __user *)value;

	if (cmd == K10A_CAPS) {
		struct k10a_caps caps = { K10A_VERSION, READ_ONCE(d->pulse.period_ns),
					  K10A_STRIDE, 0 };

		if (READ_ONCE(d->safe) < 4 || READ_ONCE(d->stopped))
			return -EAGAIN;
		return copy_to_user(arg, &caps, sizeof(caps)) ? -EFAULT : 0;
	}
	if (cmd == K10A_VSYNC)
		return wait_pulse(d, arg);
	if (cmd == K10A_WINDOW)
		return scan_window(d, arg);
	if (file->f_mode & FMODE_WRITE) {
		if (cmd == K10A_BAND)
			return band_window(d, arg);
		if (cmd == K10A_NEW_FRAME)
			return new_frame(d, arg);
		if (cmd == K10A_COMPLETE)
			return complete_frame(d, arg);
	}
	return -ENOTTY;
}

static const struct file_operations present_ops = {
	.owner = THIS_MODULE,
	.open = present_open,
	.release = present_close,
	.unlocked_ioctl = present_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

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

	guard(mutex)(&d->timeline.mutex);
	guard(spinlock_irqsave)(&d->lock);
	n = sysfs_emit(buf, "available=%d stopped=%d active=%d fixed_primary=1 verified=%u bad=%u failures=%u\n",
		       d->available, d->stopped, d->active, d->verified, d->bad, d->failures);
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
	n += sysfs_emit_at(buf, n, "timing_ready=%u upper=%u lower=%u timeouts=%u\n",
			   d->ready, d->windows[0], d->windows[1], d->window_timeouts);
	n += sysfs_emit_at(buf, n, "bands=%u,%u,%u,%u missed=%u band_timeouts=%u\n",
			   d->bands[0], d->bands[1], d->bands[2], d->bands[3],
			   d->missed, d->band_timeouts);
	n += sysfs_emit_at(buf, n, "owner=%u issued=%llu completed=%llu cancelled=%u full=%u\n",
			   d->timeline.claimed, d->timeline.issued, d->timeline.completed,
			   d->timeline.cancelled, d->timeline.full);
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
				   readl(o + 8) & 0x2224, matches(d));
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

	if (PAGE_SIZE != 4096 || d->dev || !of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-fixed-scanout") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-bootfb") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-corner-left") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-corner-right"))
		return -ENODEV;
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
	mutex_init(&d->timeline.mutex);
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
	d->mode_result = select_timing(d, mode);
	d->ready = d->active_hz && !d->stopped &&
		   locked_timing(d, d->active_hz == mode->hz ? mode->hfp : d->old_hfp);
	dev_info(dev, "K10A requested=%u measured_ns=%u active=%u commands=%u result=%d\n",
		 d->target_hz, d->measured_ns, d->active_hz, d->commands, d->mode_result);
	dev_info(dev, "K10A fixed primary, dual RDMA timings\n");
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
MODULE_DESCRIPTION("K10A fixed scanout, panel rates and RDMA timestamps");
