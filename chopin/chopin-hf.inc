/* SPDX-License-Identifier: GPL-2.0-only */
/* The K10A Android 17 sensor HAL uses the MediaTek HF manager ABI. */
#include <linux/compat.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/poll.h>
#include <linux/suspend.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

/* Only the native display profile builds this driver and notifier. */
#if __has_include("mediatek/chopin_drm/compat_inc/drm/mi_disp_notifier.h")
#include "mediatek/chopin_drm/compat_inc/drm/mi_disp_notifier.h"
#define HF_MI_DISPLAY
#endif

struct hf_event {
	s64 timestamp;
	u8 type, accuracy, action, pad;
	s32 word[16];
} __packed __aligned(4);

struct hf_packet {
	u8 type, pad[3], data[164];
};

struct hf_command {
	u8 type, action, length, padding;
	u8 data[48];
};

struct hf_identity {
	u8 type, padding[3];
	u32 gain;
	char name[16], vendor[16];
};

static_assert(sizeof(struct hf_event) == 76);
static_assert(sizeof(struct hf_packet) == 168);
static_assert(sizeof(struct hf_command) == 52);
static_assert(sizeof(struct hf_identity) == 40);

/* Only the physical devices have an identity query. The original HAL
 * also consumes the firmware's device-orientation stream on the IMU.
 */
static const struct hf_identity hf_board[] = {
	{ 1, {}, 1000, "icm40607_acc", "mtk" },
	{ 2, {}, 100, "akm09919", "akm" },
	{ 4, {}, 1000000, "icm40607_gyro", "mtk" },
	{ 5, {}, 1, "BU27030", "mtk" },
	{ 8, {}, 1, "proximity", "mtk" },
	{ 27, {}, 1, "devori", "mtk" },
	{ 82, {}, 1, "BU27030_BACK", "xiaomi" },
	{ 89, {}, 1, "prox", "ellip" },
	{ 3, {}, 1000, "orientation", "mtk" },
	{ 9, {}, 1000, "gravity", "mtk" },
	{ 10, {}, 1000, "linearacc", "mtk" },
	{ 11, {}, 1000000, "rotvec", "mtk" },
	{ 15, {}, 1000000, "grotvec", "mtk" },
	{ 17, {}, 1, "significant", "mtk" },
	{ 18, {}, 1, "stepdetector", "mtk" },
	{ 19, {}, 1, "stepcounter", "mtk" },
	{ 20, {}, 1000000, "gmrotvec", "mtk" },
	{ 22, {}, 1, "tiltdetector", "mtk" },
	{ 25, {}, 1, "pickup", "mtk" },
	{ 77, {}, 1, "als_factory_str", "xiaomi" },
	{ 78, {}, 1, "elevator_detect", "xiaomi" },
	{ 80, {}, 1, "aod", "xiaomi" },
	{ 81, {}, 1, "nonui", "xiaomi" },
	{ 84, {}, 1, "light_smd", "xiaomi" },
	{ 90, {}, 1, "cct", "xiaomi" },
	{ 91, {}, 1, "cct_factory_str", "xiaomi" },
};

#define HF_COUNT ARRAY_SIZE(hf_board)
#define HF_DEPTH 512U
#define HF_BATCH_NS (2ULL * NSEC_PER_SEC)
#define HF_WRITE_EVENT 0x1091
#define HF_MASK_INTR 0x1081
#define HF_UNMASK_INTR 0x1082
#define HF_ON_CHANGE 0xffffff01U
#define HF_ONE_SHOT 0xffffff02U
static_assert(HF_COUNT <= 32);

struct hf_reader {
	struct scp_k10a *s;
	struct list_head link;
	wait_queue_head_t wait;
	u32 head, tail;
	u32 rate[HF_COUNT];
	u64 latency[HF_COUNT];
	u8 want[HF_COUNT];
	u16 flush[HF_COUNT];
	s64 stamp[HF_COUNT];
	struct hf_event fifo[HF_DEPTH];
};

struct k10a_hf {
	struct miscdevice misc;
	struct scp_k10a *scp;
	struct notifier_block pm_nb;
#ifdef HF_MI_DISPLAY
	struct notifier_block display_nb;
#endif
	struct delayed_work reconcile;
	bool screen_off, suspended, masked, mask_dirty;
	u32 dirty, sync_retries;
	struct list_head readers;
	int irq[2];
	unsigned int users;
	bool started, stopped;
	u32 present, found, bad_event, dropped, irq_faults, commands, command_errors;
	u32 notify_mask, notify_length, header_wp, packet_wp, ring_reads, anchors, counter_syncs;
	u32 timeouts, rejected, late, wake_errors, retries, recovered;
	bool header_live;
	u32 rate[HF_COUNT];
	u64 latency[HF_COUNT];
	u64 received[HF_COUNT];
	char names[HF_COUNT][16];
	unsigned int elliptic_refs;
	s64 offset;
	bool have_offset;
};

static int hf_index(unsigned int type)
{
	int i;

	for (i = 0; i < HF_COUNT; ++i)
		if (hf_board[i].type == type)
			return i;
	return -1;
}

static bool hf_physical(u8 type)
{
	return type == 1 || type == 2 || type == 4 || type == 5 || type == 8 || type == 82;
}

static void hf_firmware_streams(struct k10a_hf *hf)
{
	bool imu = hf->present & BIT(hf_index(1));
	bool mag = hf->present & BIT(hf_index(2));
	bool gyro = hf->present & BIT(hf_index(4));
	bool als = hf->present & BIT(hf_index(5));
	int i;

	/* Types without their own physical ID are routed to the original
	 * firmware. Only deliver its actual records, including for gestures.
	 */
	for (i = 0; i < HF_COUNT; ++i) {
		bool ok;

		switch (hf_board[i].type) {
		case 3: case 11: ok = imu && mag && gyro; break;
		case 9: case 10: case 15: ok = imu && gyro; break;
		case 20: ok = imu && mag; break;
		case 8: case 89:
			/* Elliptic ultrasonic proximity runs on SCP (type 8/89). */
			ok = imu && als;
			break;
		case 17: case 18: case 19: case 22: case 25: case 27: case 78:
			ok = imu;
			break;
		case 77: case 80: case 81: case 84: case 90: case 91:
			ok = als;
			break;
		default:
			continue;
		}
		if (ok)
			hf->present |= BIT(i);
	}
}

/* Convert a firmware timestamp to Android BOOTTIME. Reject a counter that
 * isn't close to our 13 MHz architectural timer at notification time.
 */
static void hf_clock(struct k10a_hf *hf, const u8 *data, u32 len, u64 newest)
{
	s64 now = ktime_get_boottime_ns(), delta;
	bool calibrated = false;

	if (!newest || newest >= S64_MAX / 2)
		return;
	/* Short notices still carry real records. Anchor the SCP epoch to
	 * BOOTTIME on receipt of the newest one, preserving all firmware
	 * sample intervals. Only refine it with a coherent clock pair.
	 */
	delta = now - (s64)newest;
	/* The notification union starts at offset 8 on this native 64-bit
	 * ABI. The 32-bit producer index is padded up to the next u64.
	 */
	if (len >= 32 && (data[2] == 4 || data[2] == 1)) {
		u64 ts = get_unaligned_le64(data + 16);
		u64 ticks = arch_timer_read_counter() - get_unaligned_le64(data + 24);

		if (ticks <= 13000000 && ts >= newest && ts - newest < NSEC_PER_SEC) {
			delta = now - (s64)ts - div_u64(1000 * ticks, 13);
			hf->counter_syncs++;
			calibrated = true;
		}
	}
	if (!calibrated) {
		if (hf->have_offset && delta >= hf->offset &&
		    delta - hf->offset < 200 * NSEC_PER_MSEC)
			return;
		hf->anchors++;
	}
	if (hf->have_offset && abs(delta - hf->offset) < 100 * NSEC_PER_MSEC)
		hf->offset += div_s64(delta - hf->offset, 8);
	else
		hf->offset = delta;
	hf->have_offset = true;
}

static void hf_enqueue(struct hf_reader *r, const struct hf_event *event)
{
	u32 next = (r->head + 1) & (HF_DEPTH - 1);

	if (next == r->tail) {
		WRITE_ONCE(r->tail, (r->tail + 1) & (HF_DEPTH - 1));
		r->s->hf->dropped++;
	}
	r->fifo[r->head] = *event;
	WRITE_ONCE(r->head, next);
	wake_up_interruptible_poll(&r->wait, EPOLLIN | EPOLLRDNORM);
}

static void hf_dispatch(struct scp_k10a *s, void __iomem *rec)
{
	struct k10a_hf *hf = s->hf;
	u32 header = readl(rec);
	struct hf_event event = { .type = (header & 0xff) + 1, .action = header >> 8 };
	struct hf_reader *r;
	int pos = hf_index(event.type), i;
	u64 stamp = readl(rec + 4) | ((u64)readl(rec + 8) << 32);
	s64 now = ktime_get_boottime_ns();

	if (pos < 0 || !(hf->present & BIT(pos)) || event.action > 5)
		return;
	if (event.action == 1) {
		event.timestamp = now;
	} else {
		if (!hf->have_offset || !stamp || stamp >= S64_MAX / 2)
			goto invalid;
		event.timestamp = (s64)stamp + hf->offset;
		if (event.timestamp <= 0 || event.timestamp > now + 10 * NSEC_PER_MSEC ||
		    event.timestamp < now - 5 * NSEC_PER_SEC)
			goto invalid;
		for (i = 0; i < 6; i++)
			event.word[i] = readl(rec + 12 + 4 * i);
		switch (event.type) {
		case 1: case 2: case 4: case 3: case 9: case 10: case 11: case 15: case 20:
			event.accuracy = readl(rec + 40);
			break;
		case 8: case 89:
			/* Match stock 4.14 mtk_nanohub.c: preserve 2 proximity words & 250ms wake */
			memset(event.word + 2, 0, 4 * sizeof(s32));
			if (!event.action)
				pm_wakeup_event(s->dev, 250);
			break;
		case 5: case 17: case 18: case 19: case 22: case 25: case 27:
			memset(event.word + 1, 0, 5 * sizeof(s32));
			break;
		}
	}
	if (!event.action)
		hf->received[pos]++;
	list_for_each_entry(r, &hf->readers, link) {
		if (event.action == 1) {
			if (!r->flush[pos])
				continue;
			r->flush[pos]--;
		} else {
			if (!r->rate[pos])
				continue;
			if (event.action && !(r->want[pos] & BIT(event.action)))
				continue;
			if (!event.action) {
				if (event.timestamp <= r->stamp[pos]) {
					s->backwards++;
					continue;
				}
				r->stamp[pos] = event.timestamp;
			}
		}
		hf_enqueue(r, &event);
	}
	return;
invalid:
	hf->bad_event++;
}

static void hf_drain(struct scp_k10a *s, const u8 *notice, u32 len)
{
	u32 rp = readl(s->fifo);
	u32 wp = readl(s->fifo + 4);
	u32 size = readl(s->fifo + 8);
	struct k10a_hf *hf = s->hf;
	void __iomem *last;
	unsigned int n = 0;

	hf->header_wp = wp;
	hf->packet_wp = len >= 12 ? get_unaligned_le32(notice + 8) : 0;
	if (wp)
		hf->header_live = true;
	/* Prefer the producer's pointer once observed. A queued notification
	 * may have been superseded while the AP was processing a command.
	 */
	if (!hf->header_live && (notice[2] == 1 || notice[2] == 4) && len >= 12)
		wp = hf->packet_wp;
	if (!k10a_fifo_valid(rp, wp, size)) {
		s->bad_fifo++;
		return;
	}
	if (rp == wp)
		return;
	rmb();
	last = s->fifo + K10A_HEADER_BYTES + (wp ?: size) - K10A_RECORD_BYTES;
	hf_clock(hf, notice, len, readl(last + 4) | ((u64)readl(last + 8) << 32));
	while (rp != wp && n++ < 512) {
		hf->ring_reads++;
		hf_dispatch(s, s->fifo + K10A_HEADER_BYTES + rp);
		rp = k10a_next(rp);
	}
	if (rp != wp)
		s->hf->dropped += ((wp + size - rp) % size) / K10A_RECORD_BYTES;
	writel(wp, s->fifo);
}

static void hf_receive(struct scp_k10a *s, const u8 *p, u32 len)
{
	struct k10a_hf *hf = s->hf;
	int pos;

	if (p[1] == 5 && !p[2] && len >= 24 && get_unaligned_le32(p + 4) == 12) {
		pos = hf_index(p[0] + 1);
		if (pos < 0)
			return;
		hf->found |= BIT(pos);
		if (hf_board[pos].type == 8 && p[8]) {
			strscpy(hf->names[pos], (const char *)p + 8, sizeof(hf->names[pos]));
			hf->present |= BIT(pos);
		} else if (!strncmp((const char *)p + 8, hf_board[pos].name, 16)) {
			hf->present |= BIT(pos);
		}
	} else if (p[1] == 6 && s->configured) {
		if (p[2] < 32)
			hf->notify_mask |= BIT(p[2]);
		hf->notify_length = len;
		hf_drain(s, p, len);
	}
}

static irqreturn_t hf_interrupt(int irq, void *data)
{
	struct scp_k10a *s = data;
	void __iomem *reg = s->hf->irq[0] == irq ? s->m2_rx : s->m4_rx;

	guard(mutex)(&s->lock);
	if (!s->hf->stopped)
		hub_rx(s);
	if (readl(reg) & ~MPOOL_IN) {
		/* No other receiver is claimed on these two level lines. */
		disable_irq_nosync(irq);
		s->hf->irq_faults++;
	}
	return IRQ_HANDLED;
}

static int hf_start(struct scp_k10a *s)
{
	struct k10a_hf *hf = s->hf;
	int ret, i;

	if (s->attempted)
		return s->last_result;
	s->attempted = true;
	ret = hub_cold_start(s);
	if (!ret)
		ret = hub_configure(s);
	if (!ret) {
		for (i = 0; i < HF_COUNT; i++) {
			if (!hf_physical(hf_board[i].type))
				continue;
			ret = hub_query(s, hf_board[i].type - 1, 5);
			if (ret) {
				if (hf_board[i].type == 8) {
					ret = 0;
					continue;
				}
				break;
			}
		}
		if (!ret)
			ret = hub_request(s, 8);
	}
	if (s->logger_sent) {
		s->logger_bytes = readl(s->logger + 28);
		writel(0, s->logger + 8);
	}
	if (s->awake) {
		s->unlock_result = hub_awake(s, false);
		ret = ret ?: s->unlock_result;
	}
	if (!ret && !(hf->present & BIT(0)))
		ret = -ENODEV;
	if (!ret) {
		hf_firmware_streams(hf);
		hf->started = true;
		enable_irq(hf->irq[0]);
		enable_irq(hf->irq[1]);
	}
	s->last_result = ret;
	dev_info(s->dev, "HF startup=%d queried=%x confirmed=%x\n", ret, hf->found, hf->present);
	return ret;
}

static bool hf_reply_ok(struct scp_k10a *s, u32 reason)
{
	if (s->reply_reason != reason)
		return false;
	if (reason == HF_WRITE_EVENT)
		return s->reply_bytes && s->reply_status;
	return s->reply_bytes == 1 && s->reply_status == 1;
}

static int hf_exchange(struct scp_k10a *s, const u8 *msg, size_t msg_len,
		       u32 reason, int attempts)
{
	ktime_t end, begin;
	u32 prior;
	int ret, attempt;

	if (s->hf->stopped || !s->hf->started || s->hf->irq_faults)
		return -ENODEV;
	s->hf->commands++;
	ret = hub_awake(s, true);
	if (ret) {
		s->hf->wake_errors++;
		goto unlock;
	}
	hub_rx(s);
	/* Keep the same sequence for the entire transaction. Concurrent
	 * flushes must never be replayed as another flush operation.
	 */
	prior = s->messages;
	begin = ktime_get();
	for (attempt = 0; attempt < attempts; attempt++) {
		if (attempt) {
			hub_service(s, 4);
			if (s->messages != prior && s->reply_seq == s->seq &&
			    hf_reply_ok(s, reason)) {
				s->hf->late++;
				ret = 0;
				break;
			}
			s->hf->retries++;
		}
		ret = hub_tx(s, 1, msg, msg_len);
		if (ret)
			continue;
		end = ktime_add_ms(ktime_get(), 160);
		ret = -ETIMEDOUT;
		do {
			hub_rx(s);
			if (s->messages != prior && s->reply_seq == s->seq) {
				if (hf_reply_ok(s, reason)) {
					if (ktime_ms_delta(ktime_get(), begin) > 80)
						s->hf->late++;
					ret = 0;
				} else {
					s->hf->rejected++;
					ret = -EREMOTEIO;
				}
				break;
			}
			usleep_range(120, 230);
		} while (ktime_before(ktime_get(), end));
		if (!ret)
			break;
		if (ret == -ETIMEDOUT)
			s->hf->timeouts++;
		prior = s->messages;
	}
	if (!ret && attempt)
		s->hf->recovered++;
unlock:
	if (s->awake) {
		s->unlock_result = hub_awake(s, false);
		if (s->unlock_result)
			s->hf->wake_errors++;
		ret = ret ?: s->unlock_result;
	}
	if (ret)
		s->hf->command_errors++;
	return ret;
}

static int hf_command_send(struct scp_k10a *s, int index, u8 mode, u32 rate, u64 latency,
			   const u8 *extra, u8 extra_len)
{
	u8 msg[K10A_PACKET_BYTES + 48];
	size_t msg_len = K10A_PACKET_BYTES;

	if (extra_len > 48)
		return -EINVAL;
	k10a_nano_config(msg, ++s->seq, hf_board[index].type, mode != 0, rate);
	if (mode == 1 && latency) {
		put_unaligned_le64(latency, msg + 14);
		k10a_le32(msg + 30, k10a_crc(msg, 30));
	}
	if (mode == 2) {
		msg[27] = 2; /* FIFO flush */
		k10a_le32(msg + 30, k10a_crc(msg, 30));
	}
	if (mode == 3) {
		/* CONFIG_CMD_CFG_DATA (3): forward bounded factory calibration data */
		msg[9] = 20 + extra_len;
		msg[27] = 3;
		if (extra_len)
			memcpy(msg + 30, extra, extra_len);
		k10a_le32(msg + 30 + extra_len, k10a_crc(msg, 30 + extra_len));
		msg_len = K10A_PACKET_BYTES + extra_len;
	}
	return hf_exchange(s, msg, msg_len, HF_WRITE_EVENT, mode == 2 ? 1 : 3);
}

/* nanohub/main.c masks firmware interrupt 2 during AP suspend. Do not
 * disable the shared mailbox IRQ: commands and wake gestures still use it.
 */
static int hf_set_mask(struct scp_k10a *s, bool mask)
{
	u32 reason = mask ? HF_MASK_INTR : HF_UNMASK_INTR;
	u8 msg[15] = { 0x31 };
	int ret;

	k10a_le32(msg + 1, ++s->seq);
	k10a_le32(msg + 5, reason);
	msg[9] = 1;
	msg[10] = 2;
	k10a_le32(msg + 11, k10a_crc(msg, 11));
	ret = hf_exchange(s, msg, sizeof(msg), reason, 2);
	s->hf->mask_dirty = !!ret;
	if (!ret)
		s->hf->masked = mask;
	return ret;
}

static bool hf_continuous(u8 type)
{
	switch (type) {
	case 1: case 2: case 3: case 4: case 5: case 9: case 10:
	case 11: case 15: case 20: case 82: case 90:
		return true;
	default:
		return false;
	}
}

static int hf_apply(struct scp_k10a *s, int index)
{
	struct k10a_hf *hf = s->hf;
	struct hf_reader *r;
	u32 rate = 0, old = hf->rate[index];
	u64 latency = U64_MAX;
	int ret;

	list_for_each_entry(r, &hf->readers, link) {
		if (!r->rate[index])
			continue;
		rate = max(rate, r->rate[index]);
		latency = min(latency, r->latency[index]);
	}
	/* Reconcile Elliptic audio mixer demand with HF readers on type 89. */
	if (hf_board[index].type == 89 && hf->elliptic_refs) {
		rate = max(rate, HF_ON_CHANGE);
		latency = 0;
	}
	if (!rate)
		latency = 0;
	else if (READ_ONCE(hf->screen_off) && hf_continuous(hf_board[index].type))
		latency = HF_BATCH_NS;
	if (!(hf->dirty & BIT(index)) && rate == old && latency == hf->latency[index])
		return 0;
	ret = hf_command_send(s, index, rate ? 1 : 0, rate ?: old, latency, NULL, 0);
	if (!ret) {
		hf->rate[index] = rate;
		hf->latency[index] = latency;
		hf->dirty &= ~BIT(index);
	} else {
		/* An ACK may have been lost after the firmware acted. Recompute
		 * from live readers, including a disable after last close.
		 */
		hf->dirty |= BIT(index);
	}
	return ret;
}

static void hf_sync_work(struct work_struct *work)
{
	struct k10a_hf *hf = container_of(to_delayed_work(work), struct k10a_hf, reconcile);
	struct scp_k10a *s = hf->scp;
	int i;

	guard(mutex)(&s->lock);
	if (!hf->started || hf->stopped || hf->suspended)
		return;
	if (hf->masked || hf->mask_dirty)
		hf_set_mask(s, false);
	for (i = 0; i < HF_COUNT; i++)
		if (hf->rate[i] || (hf->dirty & BIT(i)))
			hf_apply(s, i);
	if (!hf->dirty && !hf->mask_dirty)
		hf->sync_retries = 0;
	else if (hf->sync_retries < 3)
		queue_delayed_work(system_freezable_wq, &hf->reconcile,
				   HZ << hf->sync_retries++);
}

#ifdef HF_MI_DISPLAY
static int hf_display_event(struct notifier_block *nb, unsigned long event, void *data)
{
	struct k10a_hf *hf = container_of(nb, struct k10a_hf, display_nb);
	struct mi_disp_notifier *notice = data;
	bool off;

	if (event != MI_DISP_DPMS_EVENT || !notice || !notice->data ||
	    notice->disp_id != MI_DISPLAY_PRIMARY)
		return NOTIFY_DONE;
	off = *(int *)notice->data != MI_DISP_DPMS_ON;
	if (off != READ_ONCE(hf->screen_off)) {
		WRITE_ONCE(hf->screen_off, off);
		/* Do not block the DSI modeset on a NanoHub transaction. */
		mod_delayed_work(system_freezable_wq, &hf->reconcile, 0);
	}
	return NOTIFY_OK;
}
#endif

static int hf_pm_event(struct notifier_block *nb, unsigned long event, void *unused)
{
	struct k10a_hf *hf = container_of(nb, struct k10a_hf, pm_nb);
	struct scp_k10a *s = hf->scp;

	if (event != PM_SUSPEND_PREPARE && event != PM_POST_SUSPEND)
		return NOTIFY_DONE;
	guard(mutex)(&s->lock);
	if (!hf->started || hf->stopped)
		return NOTIFY_DONE;
	hf->suspended = event == PM_SUSPEND_PREPARE;
	if (hf_set_mask(s, hf->suspended))
		dev_warn_ratelimited(s->dev, "NanoHub interrupt 2 mask=%u failed\n",
				     hf->suspended);
	if (!hf->suspended) {
		/* BOOTTIME may have advanced while the AP timer was stopped. */
		hf->have_offset = false;
		if (hub_awake(s, true))
			hf->wake_errors++;
		else if (hub_request(s, 8))
			hf->command_errors++;
		if (s->awake) {
			s->unlock_result = hub_awake(s, false);
			if (s->unlock_result)
				hf->wake_errors++;
		}
		hf->sync_retries = 0;
		mod_delayed_work(system_freezable_wq, &hf->reconcile, 0);
	}
	return NOTIFY_OK;
}

static int hf_open(struct inode *inode, struct file *file)
{
	struct k10a_hf *hf = container_of(file->private_data, struct k10a_hf, misc);
	struct scp_k10a *s = dev_get_drvdata(hf->misc.parent);
	struct hf_reader *r;
	int ret;

	guard(mutex)(&s->lock);
	if (hf->stopped || hf->users >= 24)
		return -EBUSY;
	ret = hf_start(s);
	if (ret)
		return ret;
	r = kvzalloc(sizeof(*r), GFP_KERNEL);
	if (!r)
		return -ENOMEM;
	r->s = s;
	init_waitqueue_head(&r->wait);
	list_add_tail(&r->link, &hf->readers);
	hf->users++;
	file->private_data = r;
	return nonseekable_open(inode, file);
}

static int hf_release(struct inode *inode, struct file *file)
{
	struct hf_reader *r = file->private_data;
	struct scp_k10a *s = r->s;
	int i;

	guard(mutex)(&s->lock);
	list_del(&r->link);
	s->hf->users--;
	for (i = 0; i < HF_COUNT; i++)
		if (!s->hf->stopped && (r->rate[i] || (s->hf->dirty & BIT(i))))
			hf_apply(s, i);
	if (s->hf->dirty && !s->hf->stopped) {
		s->hf->sync_retries = 0;
		mod_delayed_work(system_freezable_wq, &s->hf->reconcile, HZ);
	}
	kvfree_sensitive(r, sizeof(*r));
	return 0;
}

static __poll_t hf_poll(struct file *file, poll_table *wait)
{
	struct hf_reader *r = file->private_data;

	poll_wait(file, &r->wait, wait);
	if (READ_ONCE(r->s->hf->stopped))
		return EPOLLHUP;
	return READ_ONCE(r->head) != READ_ONCE(r->tail) ? EPOLLIN | EPOLLRDNORM : 0;
}

static ssize_t hf_read(struct file *file, char __user *buf, size_t n, loff_t *off)
{
	struct hf_reader *r = file->private_data;
	struct hf_event event;
	size_t copied = 0;

	if (n && n < sizeof(event))
		return -EINVAL;
	while (n - copied >= sizeof(event) && copied < HF_DEPTH * sizeof(event)) {
		mutex_lock(&r->s->lock);
		if (r->head == r->tail) {
			mutex_unlock(&r->s->lock);
			break;
		}
		event = r->fifo[r->tail];
		WRITE_ONCE(r->tail, (r->tail + 1) & (HF_DEPTH - 1));
		mutex_unlock(&r->s->lock);
		if (copy_to_user(buf + copied, &event, sizeof(event)))
			return copied ? (ssize_t)copied : -EFAULT;
		copied += sizeof(event);
	}
	return copied;
}

static ssize_t hf_write(struct file *file, const char __user *buf, size_t n, loff_t *off)
{
	struct hf_reader *r = file->private_data;
	struct scp_k10a *s = r->s;
	struct hf_command cmd;
	u32 old, rate = 0;
	u64 old_latency, latency = 0;
	s64 period, requested;
	int i, ret;

	if (n != sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(&cmd, buf, sizeof(cmd)))
		return -EFAULT;
	i = hf_index(cmd.type);
	if (i < 0 || cmd.length > sizeof(cmd.data))
		return -EINVAL;
	guard(mutex)(&s->lock);
	if (!(s->hf->present & BIT(i)) || s->hf->stopped)
		return -ENODEV;
	switch (cmd.action) {
	case 2: /* flush */
		if (!r->rate[i] || r->flush[i] == U16_MAX)
			return -EINVAL;
		r->flush[i]++;
		ret = hf_command_send(s, i, 2, s->hf->rate[i], 0, NULL, 0);
		if (ret && r->flush[i])
			r->flush[i]--;
		return ret;
	case 4: /* HF_MANAGER_SENSOR_CONFIG_CALI */
		if (!hf_physical(cmd.type) || !cmd.length || cmd.length > sizeof(cmd.data))
			return -EINVAL;
		return hf_command_send(s, i, 3, 0, 0, cmd.data, cmd.length);
	case 1: /* enable or batch */
		period = get_unaligned_le64(cmd.data);
		requested = get_unaligned_le64(cmd.data + 8);
		/* The stock Android background motion client requests 80 ms
		 * samples in 2 s batches. Keep the fastest reader and shortest
		 * latency, even for on-change clients, within our FIFO budget.
		 */
		if (requested > 0 && cmd.type != 17)
			latency = min_t(u64, requested, HF_BATCH_NS);
		if (cmd.type == 17)
			rate = HF_ONE_SHOT;
		else if (cmd.type == 8 || cmd.type == 18 || cmd.type == 19 ||
			 cmd.type == 22 || cmd.type == 25 || cmd.type == 27 ||
			 cmd.type == 89)
			rate = HF_ON_CHANGE;
		else {
			if (period <= 0 && (cmd.type == 5 || cmd.type >= 77))
				period = 100 * NSEC_PER_MSEC;
			period = clamp_t(s64, period, 5 * NSEC_PER_MSEC, NSEC_PER_SEC);
			rate = div_u64(1024ULL * NSEC_PER_SEC, period);
			if (cmd.type == 2)
				rate = min_t(u32, rate, 100 * 1024);
			if (cmd.type == 5 || cmd.type >= 77)
				rate = min_t(u32, rate, 10 * 1024);
		}
		break;
	case 0:
		break;
	default:
		/* No unbounded custom commands, firmware upload or raw passthrough. */
		return -EOPNOTSUPP;
	}
	old = r->rate[i];
	old_latency = r->latency[i];
	r->rate[i] = rate;
	r->latency[i] = latency;
	ret = hf_apply(s, i);
	if (ret) {
		r->rate[i] = old;
		r->latency[i] = old_latency;
		s->hf->sync_retries = 0;
		mod_delayed_work(system_freezable_wq, &s->hf->reconcile, HZ);
	} else if (!rate) {
		r->stamp[i] = 0;
	}
	/* This HAL expects zero rather than byte count on successful control. */
	return ret;
}

static long hf_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct hf_reader *r = file->private_data;
	struct hf_packet pkt;
	void __user *user = (void __user *)arg;
	struct k10a_hf *hf = r->s->hf;
	int i;
	bool present;

	if (_IOC_TYPE(cmd) != 'a' || _IOC_SIZE(cmd) != sizeof(pkt))
		return -ENOTTY;
	if (copy_from_user(&pkt, user, sizeof(pkt)))
		return -EFAULT;
	i = hf_index(pkt.type);
	scoped_guard(mutex, &r->s->lock) {
		if (hf->stopped)
			return -ENODEV;
		present = i >= 0 && (hf->present & BIT(i));
		switch (cmd) {
		case _IOWR('a', 1, struct hf_packet):
			pkt.data[0] = present;
			break;
		case _IOWR('a', 8, struct hf_packet):
			pkt.data[0] = hf->started;
			break;
		case _IOWR('a', 6, struct hf_packet): {
			struct hf_identity info;

			if (!present)
				return -EINVAL;
			info = hf_board[i];
			if (hf->names[i][0])
				strscpy(info.name, hf->names[i], sizeof(info.name));
			memcpy(pkt.data, &info, sizeof(info));
			break;
		}
		case _IOW('a', 2, struct hf_packet):
		case _IOW('a', 3, struct hf_packet):
		case _IOW('a', 4, struct hf_packet):
		case _IOW('a', 5, struct hf_packet):
			if (!present)
				return -EINVAL;
			if (pkt.data[0])
				r->want[i] |= BIT(_IOC_NR(cmd));
			else
				r->want[i] &= ~BIT(_IOC_NR(cmd));
			return 0;
		default:
			return -ENOTTY;
		}
	}
	return copy_to_user(user, &pkt, sizeof(pkt)) ? -EFAULT : 0;
}

static const struct file_operations hf_fops = {
	.owner = THIS_MODULE,
	.open = hf_open,
	.release = hf_release,
	.read = hf_read,
	.write = hf_write,
	.poll = hf_poll,
	.unlocked_ioctl = hf_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = compat_ptr_ioctl,
#endif
};

static ssize_t streaming_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct scp_k10a *s = dev_get_drvdata(dev);
	struct k10a_hf *hf = s->hf;
	int i, n;

	guard(mutex)(&s->lock);
	n = sysfs_emit(buf, "started=%d readers=%u found=%x present=%x commands=%u errors=%u "
		       "irq_faults=%u dropped=%u bad_time=%u synced=%u\n", hf->started,
		       hf->users, hf->found, hf->present, hf->commands, hf->command_errors,
		       hf->irq_faults, hf->dropped, hf->bad_event, hf->have_offset);
	n += sysfs_emit_at(buf, n, "screen_off=%u suspended=%u masked=%u mask_dirty=%u dirty=%x\n",
			   READ_ONCE(hf->screen_off), hf->suspended, hf->masked, hf->mask_dirty,
			   hf->dirty);
	n += sysfs_emit_at(buf, n, "seq=%u reply=%u reason=%x length=%u status=%u\n", s->seq,
			   s->reply_seq, s->reply_reason, s->reply_bytes, s->reply_status);
	n += sysfs_emit_at(buf, n, "events=%x bytes=%u header_wp=%u packet_wp=%u records=%u anchors=%u counter_syncs=%u\n",
			   hf->notify_mask, hf->notify_length, hf->header_wp, hf->packet_wp,
			   hf->ring_reads, hf->anchors, hf->counter_syncs);
	n += sysfs_emit_at(buf, n, "timeouts=%u late=%u rejected=%u retries=%u recovered=%u wake_errors=%u\n",
			   hf->timeouts, hf->late, hf->rejected, hf->retries, hf->recovered, hf->wake_errors);
	for (i = 0; i < HF_COUNT; ++i)
		n += sysfs_emit_at(buf, n, "type=%u supported=%u rate=%u received=%llu latency_ns=%llu\n",
				   hf_board[i].type, !!(hf->present & BIT(i)), hf->rate[i],
				   hf->received[i], hf->latency[i]);
	return n;
}
static DEVICE_ATTR_ADMIN_RO(streaming);

static struct attribute *hf_attrs[] = {
	&dev_attr_result.attr, &dev_attr_streaming.attr, NULL,
};
static const struct attribute_group hf_group = { .attrs = hf_attrs };

static void hf_unbind(void *data)
{
	struct scp_k10a *s = data;
	struct k10a_hf *hf = s->hf;

	misc_deregister(&hf->misc);
#ifdef HF_MI_DISPLAY
	mi_disp_unregister_client(&hf->display_nb);
#endif
	unregister_pm_notifier(&hf->pm_nb);
	mutex_lock(&s->lock);
	WRITE_ONCE(hf->stopped, true);
	mutex_unlock(&s->lock);
	cancel_delayed_work_sync(&hf->reconcile);
}

static int hf_bind(struct platform_device *pdev, struct scp_k10a *s)
{
	struct k10a_hf *hf;
	struct device *dev = &pdev->dev;
	static const char * const irq_name[] = { "mbox2", "mbox4" };
	int i, ret;

	hf = devm_kzalloc(dev, sizeof(*hf), GFP_KERNEL);
	if (!hf)
		return -ENOMEM;
	s->hf = hf;
	hf->scp = s;
	for (i = 0; i < HF_COUNT; i++)
		strscpy(hf->names[i], hf_board[i].name, sizeof(hf->names[i]));
	INIT_DELAYED_WORK(&hf->reconcile, hf_sync_work);
	INIT_LIST_HEAD(&hf->readers);
	for (i = 0; i < ARRAY_SIZE(irq_name); i++) {
		hf->irq[i] = platform_get_irq_byname(pdev, irq_name[i]);
		if (hf->irq[i] < 0)
			return hf->irq[i];
		ret = devm_request_threaded_irq(dev, hf->irq[i], NULL, hf_interrupt,
						IRQF_ONESHOT | IRQF_NO_AUTOEN | IRQF_TRIGGER_HIGH,
						"chopin-nanohub", s);
		if (ret)
			return dev_err_probe(dev, ret, "NanoHub response interrupt\n");
	}
	ret = devm_device_add_group(dev, &hf_group);
	if (ret)
		return ret;
	hf->misc = (struct miscdevice) {
		.minor = MISC_DYNAMIC_MINOR, .name = "hf_manager",
		.fops = &hf_fops, .parent = dev,
	};
	hf->pm_nb.notifier_call = hf_pm_event;
	ret = register_pm_notifier(&hf->pm_nb);
	if (ret)
		return ret;
#ifdef HF_MI_DISPLAY
	hf->display_nb.notifier_call = hf_display_event;
	ret = mi_disp_register_client(&hf->display_nb);
	if (ret)
		goto unregister_pm;
#endif
	ret = misc_register(&hf->misc);
	if (!ret)
		return devm_add_action_or_reset(dev, hf_unbind, s);
#ifdef HF_MI_DISPLAY
	mi_disp_unregister_client(&hf->display_nb);
unregister_pm:
#endif
	unregister_pm_notifier(&hf->pm_nb);
	cancel_delayed_work_sync(&hf->reconcile);
	return ret;
}
