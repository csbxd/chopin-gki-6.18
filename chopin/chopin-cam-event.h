/* SPDX-License-Identifier: GPL-2.0-only */
/* Legacy ISP6s interrupt API. Hardware events and wake requests are
 * counted independently. No status is generated on a hardware timeout.
 */
#ifndef CHOPIN_CAM_EVENT_H
#define CHOPIN_CAM_EVENT_H

struct cam_event_wait {
	u32 source, dump, clear, kind, mask, key, timeout_ms;
	u32 timing[7];
};
struct cam_event_clear {
	u32 source, key, kind, mask;
};
struct cam_event_key {
	u32 id;
	char name[32];
};
#define ISP6S_WAIT	_IOW('k', 3, struct cam_event_wait)
#define ISP6S_CLEAR	_IOW('k', 4, struct cam_event_clear)
#define ISP6S_SOF	_IOWR('k', 9, unsigned long)
#define ISP6S_NAME	_IOR('k', 14, struct cam_event_key)
#define ISP6S_FLUSH	_IOW('k', 17, struct cam_event_wait)
#define ISP6S_VSYNC	_IOWR('k', 25, u32)
#define ISP6S_VRESET	_IOW('k', 26, u32)
#define ISP6S_KEYS	32

struct isp_event_queue {
	wait_queue_head_t wait;
	atomic_t status[2][ISP6S_KEYS];
	atomic_t vsync, sof, timeouts, waiters, flushes;
};

static void isp_event_init(struct isp_event_queue *q)
{
	memset(q, 0, sizeof(*q));
	init_waitqueue_head(&q->wait);
}

static void isp_event_post(struct isp_event_queue *q, u32 sig, u32 dma, bool sv)
{
	u32 bits = sig & (sv ? 0x184f : 0x1404f);
	int k;

	if (!bits && !dma)
		return;
	if (bits & BIT(0))
		atomic_inc(&q->vsync);
	if (bits & BIT(6))
		atomic_inc(&q->sof);
	for (k = 0; k < ISP6S_KEYS; k++) {
		if (bits)
			atomic_or(bits, &q->status[0][k]);
		if (dma)
			atomic_or(dma, &q->status[1][k]);
	}
	wake_up_interruptible_all(&q->wait);
}

/* One outstanding consume per named client and status bit. A file
 * reference pins the controller until the last waiter has returned.
 */
static int isp_event_consume(struct isp_event_queue *q, const struct cam_event_wait *req)
{
	atomic_t *pending;
	long remaining;

	if (req->kind >= 2 || req->key >= ISP6S_KEYS || !req->mask || req->clear > 3)
		return -EINVAL;
	pending = &q->status[req->kind][req->key];
	if (req->clear == 1 || req->clear == 2)
		atomic_andnot(req->mask, pending);
	if (req->clear == 2)
		return 0;
	if (req->clear == 3)
		atomic_set(pending, 0);
	remaining = msecs_to_jiffies(req->timeout_ms);
	atomic_inc(&q->waiters);
	do {
		remaining = wait_event_interruptible_timeout(q->wait,
				atomic_read(pending) & req->mask, remaining);
		if (remaining <= 0)
			break;
		if (atomic_fetch_andnot(req->mask, pending) & req->mask)
			break;
	} while (remaining > 0);
	atomic_dec(&q->waiters);
	if (!remaining) {
		atomic_inc(&q->timeouts);
		/* Match the errno returned by the original ISP_WaitIrq. */
		return -EFAULT;
	}
	return remaining < 0 ? remaining : 0;
}
#endif
