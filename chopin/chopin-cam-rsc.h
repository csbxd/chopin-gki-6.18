/* SPDX-License-Identifier: GPL-2.0-only */
/* MT6893 IPE Rolling Shutter Compensation (/dev/camera-rsc).
 * Every DMA address must belong to a live non-firmware camera DMA-BUF.
 * Hardware execution uses real GIC IRQ 358 and the IPE/LARB20 M4U0 path.
 */
#ifndef CHOPIN_CAM_RSC_H
#define CHOPIN_CAM_RSC_H

#define RSC_MAX_FRAMES	6
#define RSC_RING_SIZE	4
#define RSC_INT_ST	BIT(0)

enum rsc_irq_clear {
	RSC_IRQ_CLEAR_NONE,
	RSC_IRQ_CLEAR_WAIT,
	RSC_IRQ_WAIT_CLEAR,
	RSC_IRQ_CLEAR_STATUS,
	RSC_IRQ_CLEAR_ALL,
};

struct rsc_wait_irq {
	u32 clear, type, status, timeout;
	s32 user_key, pid;
	u32 dump_reg;
};

struct rsc_clear_irq {
	u32 type;
	s32 user_key;
	u32 status;
};

struct rsc_config {
	u32 ctrl, size;
	u32 imgi_c_base, imgi_c_fd, imgi_c_offset, imgi_c_stride;
	u32 imgi_p_base, imgi_p_fd, imgi_p_offset, imgi_p_stride;
	u32 mvi_base, mvi_fd, mvi_offset, mvi_stride;
	u32 apli_c_base, apli_c_fd, apli_c_offset;
	u32 apli_p_base, apli_p_fd, apli_p_offset;
	u32 mvo_base, mvo_fd, mvo_offset, mvo_stride;
	u32 bvo_base, bvo_fd, bvo_offset, bvo_stride;
	u32 mv_offset, gmv_offset, cand_num;
	u32 rand_horz_lut, rand_vert_lut;
	u32 sad_ctrl, sad_edge_gain_ctrl, sad_crnr_gain_ctrl;
	u32 still_strip_ctrl0, still_strip_ctrl1;
	u32 rand_pnlty_ctrl, rand_pnlty_gain_ctrl0, rand_pnlty_gain_ctrl1;
	u32 sta_0;
};

struct rsc_request {
	u32 count, pad;
	u64 configs;
};

#define RSC_MAGIC	'r'
#define RSC_IOC_RESET		_IO(RSC_MAGIC, 0)
#define RSC_IOC_WAIT_IRQ	_IOW(RSC_MAGIC, 5, struct rsc_wait_irq)
#define RSC_IOC_CLEAR_IRQ	_IOW(RSC_MAGIC, 6, struct rsc_clear_irq)
#define RSC_IOC_ENQUE_REQ	_IOWR(RSC_MAGIC, 9, struct rsc_request)
#define RSC_IOC_DEQUE_REQ	_IOWR(RSC_MAGIC, 12, struct rsc_request)

enum rsc_slot_state {
	RSC_SLOT_EMPTY,
	RSC_SLOT_PENDING,
	RSC_SLOT_RUNNING,
	RSC_SLOT_DONE,
};

struct rsc_slot {
	enum rsc_slot_state state;
	u32 count;
	struct rsc_config frames[RSC_MAX_FRAMES];
};

struct rsc_client {
	struct miscdevice misc;
	struct receiver *r;
	void __iomem *regs;
	int irq, last;
	spinlock_t irq_lock;
	wait_queue_head_t wq, idle_wq;
	struct rsc_slot ring[RSC_RING_SIZE];
	u32 wr_idx, hw_idx, rd_idx, active_frame;
	u32 done_count, irq_status;
	u32 opens, users, resets, enques, deques, waits, clears;
	u32 irqs, frames_done, reqs_done, timeouts, errors, bad_addr;
	u32 last_size, last_ctrl, last_sta;
	u64 requests;
	bool verified, enabled, irq_enabled, busy;
};

static bool rsc_powered(struct receiver *r)
{
	struct image_bus *b = r->images;

	if (!dip_powered(r))
		return false;
	return (readl(b->unit[2].pwr) & 0x111f) == 0xd &&
	       !(readl(b->unit[2].cg) & IPE_GATES) &&
	       (readl(b->larb[2] + 0x390) & 0xff01) == 0xaa01 &&
	       (readl(b->larb[2] + 0x394) & 0xff01) == 0xaa01;
}

static bool rsc_live(struct rsc_client *c)
{
	return c && READ_ONCE(c->enabled) && c->verified &&
	       isp_ready(c->r) && rsc_powered(c->r);
}

static int rsc_hw_reset(struct rsc_client *c)
{
	u32 val;
	int rc;

	writel(0x1, c->regs + 0x00);
	rc = readl_poll_timeout(c->regs + 0x00, val, (val & 0x2) == 0x2, 5, 5000);
	if (rc) {
		c->last_sta = val;
		return rc;
	}
	writel(0x11, c->regs + 0x00);
	writel(0x10, c->regs + 0x00);
	writel(0x0, c->regs + 0x00);
	writel(0x0, c->regs + 0x04);
	val = readl(c->regs + 0x00);
	if ((val & 0x11) || (readl(c->regs + 0x04) & 1)) {
		c->last_sta = val;
		return -EIO;
	}
	c->resets++;
	return 0;
}

static void rsc_hw_start(struct rsc_client *c, const struct rsc_config *cfg)
{
	void __iomem *regs = c->regs;

	writel(0x1, regs + 0x10);
	writel(cfg->ctrl, regs + 0x18);
	writel(cfg->size, regs + 0x1c);
	writel(cfg->apli_c_base, regs + 0xb4);
	writel(cfg->apli_p_base, regs + 0xb8);
	writel(cfg->imgi_c_base, regs + 0x9c);
	writel(cfg->imgi_p_base, regs + 0xa4);
	writel(cfg->imgi_c_stride, regs + 0xa0);
	writel(cfg->imgi_p_stride, regs + 0xa8);
	writel(cfg->mvi_base, regs + 0xac);
	writel(cfg->mvi_stride, regs + 0xb0);
	writel(cfg->mvo_base, regs + 0xbc);
	writel(cfg->mvo_stride, regs + 0xc0);
	writel(cfg->bvo_base, regs + 0xc4);
	writel(cfg->bvo_stride, regs + 0xc8);
	writel(cfg->mv_offset, regs + 0x28);
	writel(cfg->gmv_offset, regs + 0x2c);
	writel(cfg->cand_num, regs + 0x34);
	writel(cfg->rand_horz_lut, regs + 0x60);
	writel(cfg->rand_vert_lut, regs + 0x64);
	writel(cfg->sad_ctrl, regs + 0x6c);
	writel(cfg->sad_edge_gain_ctrl, regs + 0x70);
	writel(cfg->sad_crnr_gain_ctrl, regs + 0x74);
	writel(cfg->still_strip_ctrl0, regs + 0x78);
	writel(cfg->still_strip_ctrl1, regs + 0x7c);
	writel(cfg->rand_pnlty_ctrl, regs + 0x88);
	writel(cfg->rand_pnlty_gain_ctrl0, regs + 0x8c);
	writel(cfg->rand_pnlty_gain_ctrl1, regs + 0x90);
	writel(0x1111, regs + 0x08);
	writel(0x1, regs + 0x04);
}

static irqreturn_t rsc_irq_handler(int irq, void *data)
{
	struct rsc_client *c = data;
	u32 status;
	bool wake_wait = false, wake_idle = false;
	unsigned long flags;

	status = readl(c->regs + 0x14);
	spin_lock_irqsave(&c->irq_lock, flags);
	c->irqs++;
	if (!READ_ONCE(c->irq_enabled)) {
		spin_unlock_irqrestore(&c->irq_lock, flags);
		return IRQ_HANDLED;
	}
	if ((status & RSC_INT_ST) && c->busy) {
		struct rsc_slot *slot = &c->ring[c->hw_idx];
		u32 sta;

		writel(0, c->regs + 0x04);
		sta = readl(c->regs + 0x100);
		c->last_sta = sta;
		if (slot->state == RSC_SLOT_RUNNING && c->active_frame < slot->count) {
			slot->frames[c->active_frame].sta_0 = sta;
			c->frames_done++;
			c->active_frame++;
			if (c->active_frame < slot->count) {
				rsc_hw_start(c, &slot->frames[c->active_frame]);
			} else {
				slot->state = RSC_SLOT_DONE;
				c->hw_idx = (c->hw_idx + 1) % RSC_RING_SIZE;
				c->done_count++;
				c->irq_status |= RSC_INT_ST;
				c->reqs_done++;
				wake_wait = true;
				if (c->ring[c->hw_idx].state == RSC_SLOT_PENDING) {
					c->ring[c->hw_idx].state = RSC_SLOT_RUNNING;
					c->active_frame = 0;
					rsc_hw_start(c, &c->ring[c->hw_idx].frames[0]);
				} else {
					c->busy = false;
					wake_idle = true;
				}
			}
		} else {
			c->busy = false;
			wake_idle = true;
		}
	}
	spin_unlock_irqrestore(&c->irq_lock, flags);
	if (wake_wait)
		wake_up_interruptible_all(&c->wq);
	if (wake_idle)
		wake_up_all(&c->idle_wq);
	return IRQ_HANDLED;
}

static int rsc_validate_frame(struct rsc_client *c, const struct rsc_config *cfg)
{
	struct cam_heap *h = c->r->heap;
	u32 w = cfg->size & 0x1ff;
	u32 rows = ((cfg->size >> 16) & 0x1ff) + 1;
	u32 mv_rows = rows >> 1;

	if (!w || rows < 2) {
		c->bad_addr = 1;
		return -EINVAL;
	}
	guard(mutex)(&h->map_lock);
	if (!cfg->imgi_c_base || cfg->imgi_c_stride < w || cfg->imgi_c_stride > 4096 ||
	    !preview_span(h, cfg->imgi_c_base, 0, cfg->imgi_c_stride * rows)) {
		c->bad_addr = 2;
		return -ERANGE;
	}
	if (!cfg->imgi_p_base || cfg->imgi_p_stride < w || cfg->imgi_p_stride > 4096 ||
	    !preview_span(h, cfg->imgi_p_base, 0, cfg->imgi_p_stride * rows)) {
		c->bad_addr = 3;
		return -ERANGE;
	}
	if (!cfg->mvo_base || cfg->mvo_stride > 4096 ||
	    !preview_span(h, cfg->mvo_base, 0, max_t(u32, cfg->mvo_stride * mv_rows, 16U))) {
		c->bad_addr = 4;
		return -ERANGE;
	}
	if (cfg->mvi_base && (cfg->mvi_stride > 4096 ||
	    !preview_span(h, cfg->mvi_base, 0, max_t(u32, cfg->mvi_stride * mv_rows, 16U)))) {
		c->bad_addr = 5;
		return -ERANGE;
	}
	if (cfg->bvo_base && (cfg->bvo_stride > 4096 ||
	    !preview_span(h, cfg->bvo_base, 0, max_t(u32, cfg->bvo_stride * mv_rows, 16U)))) {
		c->bad_addr = 6;
		return -ERANGE;
	}
	if (cfg->apli_c_base && !preview_span(h, cfg->apli_c_base, 0, 16)) {
		c->bad_addr = 7;
		return -ERANGE;
	}
	if (cfg->apli_p_base && !preview_span(h, cfg->apli_p_base, 0, 16)) {
		c->bad_addr = 8;
		return -ERANGE;
	}
	return 0;
}

static void rsc_reset_ring(struct rsc_client *c)
{
	unsigned long flags;

	spin_lock_irqsave(&c->irq_lock, flags);
	memset(c->ring, 0, sizeof(c->ring));
	c->wr_idx = c->hw_idx = c->rd_idx = c->active_frame = 0;
	c->done_count = c->irq_status = 0;
	c->busy = false;
	spin_unlock_irqrestore(&c->irq_lock, flags);
}

static int rsc_quiesce(struct rsc_client *c)
{
	unsigned long flags;
	bool still_busy;

	if (!c)
		return 0;
	WRITE_ONCE(c->enabled, false);
	wake_up_interruptible_all(&c->wq);
	if (c->irq_enabled) {
		wait_event_timeout(c->idle_wq, !READ_ONCE(c->busy), msecs_to_jiffies(200));
		WRITE_ONCE(c->irq_enabled, false);
		disable_irq(c->irq);
	}
	spin_lock_irqsave(&c->irq_lock, flags);
	still_busy = c->busy;
	spin_unlock_irqrestore(&c->irq_lock, flags);
	if (still_busy || (rsc_powered(c->r) && (readl(c->regs + 0x04) & 1))) {
		c->r->cam->fault = true;
		return -EBUSY;
	}
	if (rsc_powered(c->r)) {
		writel(0, c->regs + 0x10);
		readl(c->regs + 0x14);
	}
	rsc_reset_ring(c);
	return 0;
}

static int rsc_trial(struct receiver *r)
{
	struct rsc_client *c = r->rsc;
	u32 before_irqs;
	int rc;

	if (!c || !r->dip || !r->dip->verified || c->verified || r->armed || r->held ||
	    r->cam->fault || READ_ONCE(r->heap->map_count) ||
	    (!r->heap->online && atomic_read(&r->heap->clients)))
		return -EBUSY;
	rc = raw_session_start(r->raw, false);
	if (rc)
		return rc;
	rc = image_start(r->images, false);
	if (!rc) {
		if (!rsc_powered(r) || (readl(c->regs + 0x04) & 1)) {
			rc = -EBUSY;
		} else {
			rc = rsc_hw_reset(c);
			if (!rc) {
				readl(c->regs + 0x14);
				before_irqs = c->irqs;
				WRITE_ONCE(c->irq_enabled, true);
				enable_irq(c->irq);
				usleep_range(500, 1000);
				WRITE_ONCE(c->irq_enabled, false);
				disable_irq(c->irq);
				if (c->irqs != before_irqs || (readl(c->regs + 0x04) & 1))
					rc = -EIO;
			}
		}
		if (!r->cam->fault)
			rc = image_stop(r->images) ?: rc;
	}
	if (!r->cam->fault && !r->owned_img)
		rc = raw_session_stop(r->raw) ?: rc;
	c->last = rc;
	if (!rc)
		c->verified = true;
	return rc;
}

static int rsc_open(struct inode *inode, struct file *file)
{
	struct rsc_client *c = container_of(file->private_data, struct rsc_client, misc);
	int rc;

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&c->r->cam->lock);
	if (!rsc_live(c))
		return -EHOSTDOWN;
	if (c->users >= 32)
		return -EMFILE;
	if (!c->users) {
		rc = rsc_hw_reset(c);
		if (rc)
			return c->last = rc;
		readl(c->regs + 0x14);
		rsc_reset_ring(c);
		WRITE_ONCE(c->irq_enabled, true);
		enable_irq(c->irq);
	}
	c->users++;
	c->opens++;
	file->private_data = c;
	return 0;
}

static int rsc_release(struct inode *inode, struct file *file)
{
	struct rsc_client *c = file->private_data;

	guard(mutex)(&c->r->cam->lock);
	if (!--c->users && c->irq_enabled) {
		wait_event_timeout(c->idle_wq, !READ_ONCE(c->busy), msecs_to_jiffies(200));
		WRITE_ONCE(c->irq_enabled, false);
		disable_irq(c->irq);
		if (c->busy || (rsc_powered(c->r) && (readl(c->regs + 0x04) & 1)))
			c->r->cam->fault = true;
		else if (rsc_powered(c->r)) {
			writel(0, c->regs + 0x10);
			readl(c->regs + 0x14);
		}
		rsc_reset_ring(c);
	}
	return 0;
}

static int rsc_do_enque(struct rsc_client *c, void __user *data)
{
	struct rsc_request req;
	struct rsc_config frames[RSC_MAX_FRAMES];
	unsigned long flags;
	u32 i;
	int rc;

	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	if (!req.count || req.count > RSC_MAX_FRAMES || !req.configs)
		return -EINVAL;
	if (copy_from_user(frames, u64_to_user_ptr(req.configs),
			   req.count * sizeof(frames[0])))
		return -EFAULT;
	c->last_ctrl = frames[0].ctrl;
	c->last_size = frames[0].size;
	for (i = 0; i < req.count; i++) {
		rc = rsc_validate_frame(c, &frames[i]);
		if (rc)
			return rc;
	}
	spin_lock_irqsave(&c->irq_lock, flags);
	if (c->ring[c->wr_idx].state != RSC_SLOT_EMPTY) {
		spin_unlock_irqrestore(&c->irq_lock, flags);
		return -EAGAIN;
	}
	c->ring[c->wr_idx].count = req.count;
	memcpy(c->ring[c->wr_idx].frames, frames, req.count * sizeof(frames[0]));
	c->ring[c->wr_idx].state = RSC_SLOT_PENDING;
	c->wr_idx = (c->wr_idx + 1) % RSC_RING_SIZE;
	c->enques++;
	if (!c->busy && c->ring[c->hw_idx].state == RSC_SLOT_PENDING) {
		c->ring[c->hw_idx].state = RSC_SLOT_RUNNING;
		c->active_frame = 0;
		c->busy = true;
		rsc_hw_start(c, &c->ring[c->hw_idx].frames[0]);
	}
	spin_unlock_irqrestore(&c->irq_lock, flags);
	return 0;
}

static int rsc_do_wait(struct rsc_client *c, void __user *data)
{
	struct rsc_wait_irq w;
	unsigned long flags;
	long rem;

	if (copy_from_user(&w, data, sizeof(w)))
		return -EFAULT;
	if (w.type != 0)
		return -EINVAL;
	if (w.clear == RSC_IRQ_CLEAR_STATUS) {
		spin_lock_irqsave(&c->irq_lock, flags);
		c->irq_status &= ~w.status;
		spin_unlock_irqrestore(&c->irq_lock, flags);
		return 0;
	}
	if (w.clear == RSC_IRQ_CLEAR_WAIT || w.clear == RSC_IRQ_CLEAR_ALL) {
		spin_lock_irqsave(&c->irq_lock, flags);
		if (w.clear == RSC_IRQ_CLEAR_ALL) {
			c->irq_status = 0;
			c->done_count = 0;
		} else {
			c->irq_status &= ~w.status;
			if (w.status & RSC_INT_ST)
				c->done_count = 0;
		}
		spin_unlock_irqrestore(&c->irq_lock, flags);
	}
	rem = wait_event_interruptible_timeout(
		c->wq,
		(READ_ONCE(c->irq_status) & (w.status ?: RSC_INT_ST)) ||
		!READ_ONCE(c->enabled),
		msecs_to_jiffies(clamp_t(u32, w.timeout, 1U, 10000U)));
	if (rem < 0)
		return -ERESTARTSYS;
	if (!READ_ONCE(c->enabled))
		return -EHOSTDOWN;
	spin_lock_irqsave(&c->irq_lock, flags);
	if (!(c->irq_status & (w.status ?: RSC_INT_ST))) {
		c->timeouts++;
		spin_unlock_irqrestore(&c->irq_lock, flags);
		return -EFAULT;
	}
	if (w.clear == RSC_IRQ_WAIT_CLEAR) {
		if (c->done_count)
			c->done_count--;
		if (!c->done_count)
			c->irq_status &= ~RSC_INT_ST;
	}
	c->waits++;
	spin_unlock_irqrestore(&c->irq_lock, flags);
	w.status = RSC_INT_ST;
	if (copy_to_user(data, &w, sizeof(w)))
		return -EFAULT;
	return 0;
}

static int rsc_do_deque(struct rsc_client *c, void __user *data)
{
	struct rsc_request req;
	struct rsc_config out[RSC_MAX_FRAMES];
	unsigned long flags;
	u32 count = 0;

	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	if (!req.configs)
		return -EFAULT;
	spin_lock_irqsave(&c->irq_lock, flags);
	if (c->ring[c->rd_idx].state == RSC_SLOT_DONE) {
		count = c->ring[c->rd_idx].count;
		memcpy(out, c->ring[c->rd_idx].frames, count * sizeof(out[0]));
		c->ring[c->rd_idx].state = RSC_SLOT_EMPTY;
		c->ring[c->rd_idx].count = 0;
		c->rd_idx = (c->rd_idx + 1) % RSC_RING_SIZE;
		c->deques++;
	}
	spin_unlock_irqrestore(&c->irq_lock, flags);
	if (count && copy_to_user(u64_to_user_ptr(req.configs), out, count * sizeof(out[0])))
		return -EFAULT;
	req.count = count;
	if (copy_to_user(data, &req, sizeof(req)))
		return -EFAULT;
	return 0;
}

static long rsc_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct rsc_client *c = file->private_data;
	void __user *data = (void __user *)arg;
	struct rsc_clear_irq clr;
	unsigned long flags;
	int rc;

	if (!camera_uid())
		return -EACCES;
	if (_IOC_TYPE(cmd) != RSC_MAGIC)
		return -ENOTTY;
	if (_IOC_NR(cmd) < 64)
		c->requests |= BIT_ULL(_IOC_NR(cmd));
	if (cmd == RSC_IOC_WAIT_IRQ) {
		if (!READ_ONCE(c->enabled))
			return -EHOSTDOWN;
		rc = rsc_do_wait(c, data);
		if (rc) {
			c->errors++;
			c->last = rc;
		}
		return rc;
	}
	if (cmd == RSC_IOC_DEQUE_REQ) {
		if (!READ_ONCE(c->enabled))
			return -EHOSTDOWN;
		rc = rsc_do_deque(c, data);
		if (rc) {
			c->errors++;
			c->last = rc;
		}
		return rc;
	}
	guard(mutex)(&c->r->cam->lock);
	if (!rsc_live(c))
		return -EHOSTDOWN;
	switch (cmd) {
	case RSC_IOC_RESET:
		if (READ_ONCE(c->busy))
			rc = -EBUSY;
		else
			rc = rsc_hw_reset(c);
		break;
	case RSC_IOC_CLEAR_IRQ:
		if (copy_from_user(&clr, data, sizeof(clr))) {
			rc = -EFAULT;
			break;
		}
		if (clr.type != 0) {
			rc = -EINVAL;
			break;
		}
		spin_lock_irqsave(&c->irq_lock, flags);
		c->irq_status &= ~clr.status;
		c->clears++;
		spin_unlock_irqrestore(&c->irq_lock, flags);
		rc = 0;
		break;
	case RSC_IOC_ENQUE_REQ:
		rc = rsc_do_enque(c, data);
		break;
	default:
		rc = -ENOTTY;
	}
	if (rc) {
		c->errors++;
		c->last = rc;
	}
	return rc;
}

static const struct file_operations rsc_ops = {
	.owner = THIS_MODULE, .open = rsc_open, .release = rsc_release,
	.unlocked_ioctl = rsc_ioctl,
};

static int rsc_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct rsc_client *c;
	int rc;

	BUILD_BUG_ON(sizeof(struct rsc_config) != 168);
	BUILD_BUG_ON(sizeof(struct rsc_request) != 16);
	BUILD_BUG_ON(sizeof(struct rsc_wait_irq) != 28);
	BUILD_BUG_ON(sizeof(struct rsc_clear_irq) != 12);
	c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	c->r = r;
	c->regs = r->images->unit[2].core;
	spin_lock_init(&c->irq_lock);
	init_waitqueue_head(&c->wq);
	init_waitqueue_head(&c->idle_wq);
	c->irq = platform_get_irq(to_platform_device(dev), K10A_ISP_LINES + 1);
	if (c->irq < 0)
		return c->irq;
	rc = devm_request_irq(dev, c->irq, rsc_irq_handler,
			      IRQF_NO_AUTOEN | IRQF_NO_THREAD | IRQF_TRIGGER_HIGH, "rsc", c);
	if (rc)
		return rc;
	c->misc = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "camera-rsc",
		.fops = &rsc_ops, .parent = dev, .mode = 0600 };
	rc = misc_register(&c->misc);
	if (rc)
		return rc;
	r->rsc = c;
	return devm_add_action_or_reset(dev, receiver_drop, &c->misc);
}

static int rsc_stats(struct receiver *r, char *buf, int n)
{
	struct rsc_client *c = r->rsc;

	if (!c)
		return 0;
	return sysfs_emit_at(buf, n, "rsc_ready=%u enabled=%u opens=%u users=%u resets=%u enques=%u deques=%u waits=%u irqs=%u frames=%u done=%u timeouts=%u errors=%u bad=%u last=%d requests=%llx size=%x ctrl=%x sta=%x\n",
			     c->verified, READ_ONCE(c->enabled), c->opens, c->users, c->resets,
			     c->enques, c->deques, c->waits, c->irqs, c->frames_done,
			     c->reqs_done, c->timeouts, c->errors, c->bad_addr, c->last,
			     c->requests, c->last_size, c->last_ctrl, c->last_sta);
}
#endif
