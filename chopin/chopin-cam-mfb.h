/* SPDX-License-Identifier: GPL-2.0-only */
/* MT6893 IMGSYS1 Multi-Scale Scaler (MSS @ 0x15012000) and Multi-Scale Fusion
 * (MSF @ 0x15010000) hardware driver (/dev/camera-mfb).
 * Every DMA/CQ/TDRI address must belong to a live non-firmware camera DMA-BUF.
 * Uses LARB9 MFB ports 18..25 on cam_m4u (M4U1), isolated from display M4U0.
 */
#ifndef CHOPIN_CAM_MFB_H
#define CHOPIN_CAM_MFB_H

#define MFB_MAX_FRAMES		32U
#define MFB_MAX_TPIPES		64U
#define MFB_RING_SIZE		8U
#define MFB_INT_ST		BIT(0)
#define MFB_MAGIC		'm'

enum mfb_irq_clear {
	MFB_IRQ_CLEAR_NONE,
	MFB_IRQ_CLEAR_WAIT,
	MFB_IRQ_WAIT_CLEAR,
	MFB_IRQ_CLEAR_STATUS,
	MFB_IRQ_CLEAR_ALL,
};

enum mfb_irq_type {
	MFB_IRQ_TYPE_MSS,
	MFB_IRQ_TYPE_MSF,
	MFB_IRQ_TYPE_AMOUNT,
};

struct mfb_reg_struct {
	u32 module;
	u32 addr;
	u32 val;
};

struct mfb_reg_io {
	u64 data;
	u32 count;
	u32 pad;
};

struct mfb_wait_irq {
	u32 clear;
	u32 type;
	u32 status;
	u32 timeout;
	s32 user_key;
	s32 pid;
	u32 dump_reg;
};

struct mfb_clear_irq {
	u32 type;
	s32 user_key;
	u32 status;
};

struct mfb_mss_dma {
	u32 iy_base, ic_base, oy_base, oc_base;
};

struct mfb_mss_config {
	u32 cmdq_enable[MFB_MAX_TPIPES];
	u32 cmdq_base[MFB_MAX_TPIPES];
	u32 cqlp_cmd_num[MFB_MAX_TPIPES];
	u32 cqlp_eng_en;
	u32 tdri_base[MFB_MAX_TPIPES];
	struct mfb_mss_dma dmas[MFB_MAX_TPIPES];
	u32 update_dma_en[MFB_MAX_TPIPES];
	u32 tpipe_used;
	u64 qos;
};

struct mfb_msf_config {
	u32 cmdq_enable[MFB_MAX_TPIPES];
	u32 cmdq_base[MFB_MAX_TPIPES];
	u32 cqlp_cmd_num[MFB_MAX_TPIPES];
	u32 cqlp_eng_en;
	u32 tdri_base[MFB_MAX_TPIPES];
	u32 tdri_ofst[MFB_MAX_TPIPES];
	u32 tdri_xsize[MFB_MAX_TPIPES];
	u32 tpipe_used;
	u64 qos;
};

struct mfb_mss_request {
	u32 req_num, pad0;
	u64 configs;
	u32 exec, pad1;
};

struct mfb_msf_request {
	u32 req_num, pad0;
	u64 configs;
	u32 exec, pad1;
};

#define MFB_IOC_MSS_RESET		_IO(MFB_MAGIC, 0)
#define MFB_IOC_MSF_RESET		_IO(MFB_MAGIC, 1)
#define MFB_IOC_MSS_DUMP_REG		_IO(MFB_MAGIC, 2)
#define MFB_IOC_MSF_DUMP_REG		_IO(MFB_MAGIC, 3)
#define MFB_IOC_MSS_DUMP_ISR_LOG	_IO(MFB_MAGIC, 4)
#define MFB_IOC_MSF_DUMP_ISR_LOG	_IO(MFB_MAGIC, 5)
#define MFB_IOC_MSS_READ_REG		_IOWR(MFB_MAGIC, 6, struct mfb_reg_io)
#define MFB_IOC_MSF_READ_REG		_IOWR(MFB_MAGIC, 7, struct mfb_reg_io)
#define MFB_IOC_MSS_WRITE_REG		_IOWR(MFB_MAGIC, 8, struct mfb_reg_io)
#define MFB_IOC_MSF_WRITE_REG		_IOWR(MFB_MAGIC, 9, struct mfb_reg_io)
#define MFB_IOC_MSS_WAIT_IRQ		_IOW(MFB_MAGIC, 10, struct mfb_wait_irq)
#define MFB_IOC_MSF_WAIT_IRQ		_IOW(MFB_MAGIC, 11, struct mfb_wait_irq)
#define MFB_IOC_MSS_CLEAR_IRQ		_IOW(MFB_MAGIC, 12, struct mfb_clear_irq)
#define MFB_IOC_MSF_CLEAR_IRQ		_IOW(MFB_MAGIC, 13, struct mfb_clear_irq)
#define MFB_IOC_MSS_ENQUE_REQ		_IOWR(MFB_MAGIC, 14, struct mfb_mss_request)
#define MFB_IOC_MSF_ENQUE_REQ		_IOWR(MFB_MAGIC, 15, struct mfb_msf_request)
#define MFB_IOC_MSS_DEQUE_REQ		_IOWR(MFB_MAGIC, 16, struct mfb_mss_request)
#define MFB_IOC_MSF_DEQUE_REQ		_IOWR(MFB_MAGIC, 17, struct mfb_msf_request)

struct mfb_done_batch {
	void *frames;
	u32 count;
	u32 exec;
};

struct mfb_file {
	struct mfb_client *c;
	spinlock_t lock;
	struct mfb_done_batch mss_ring[MFB_RING_SIZE];
	struct mfb_done_batch msf_ring[MFB_RING_SIZE];
	u32 mss_wr, mss_rd, mss_done, mss_status;
	u32 msf_wr, msf_rd, msf_done, msf_status;
	s32 id;
};

struct mfb_client {
	struct miscdevice misc;
	struct receiver *r;
	void __iomem *msf, *mss;
	struct mutex mss_lock, msf_lock;
	wait_queue_head_t wq;
	u32 opens, users, resets, reads, writes_blocked;
	u32 mss_enques, mss_deques, mss_waits, mss_tiles, mss_timeouts;
	u32 msf_enques, msf_deques, msf_waits, msf_tiles, msf_timeouts;
	u32 errors, bad_addr, last_mss_sta, last_msf_sta, last_tpipe;
	u64 requests;
	int last;
	bool enabled, mss_busy, msf_busy;
};

static bool mfb_powered(struct receiver *r)
{
	struct image_bus *b = r->images;
	int port;

	if (!dip_powered(r))
		return false;
	if (readl(b->unit[0].cg) & IMAGE1_GATES)
		return false;
	for (port = 18; port <= 25; port++)
		if ((readl(b->larb[0] + 0x380 + 4 * port) & 0xff01) != 0xaa01)
			return false;
	return true;
}

static bool mfb_live(struct mfb_client *c)
{
	return c && READ_ONCE(c->enabled) && isp_ready(c->r) && mfb_powered(c->r);
}

static int mfb_validate_mss(struct mfb_client *c, const struct mfb_mss_config *cfg)
{
	struct cam_heap *h = c->r->heap;
	u32 t;

	if (!cfg->tpipe_used || cfg->tpipe_used > MFB_MAX_TPIPES) {
		c->bad_addr = 1;
		return -EINVAL;
	}
	guard(mutex)(&h->map_lock);
	for (t = 0; t < cfg->tpipe_used; t++) {
		if (!cfg->cmdq_base[t] || !preview_span(h, cfg->cmdq_base[t], 0, 16)) {
			c->bad_addr = 2;
			return -ERANGE;
		}
		if (cfg->tdri_base[t] && !preview_span(h, cfg->tdri_base[t], 0, 16)) {
			c->bad_addr = 3;
			return -ERANGE;
		}
		if (cfg->update_dma_en[t] == 1) {
			const struct mfb_mss_dma *d = &cfg->dmas[t];

			if ((d->iy_base && !preview_span(h, d->iy_base, 0, 1)) ||
			    (d->ic_base && !preview_span(h, d->ic_base, 0, 1)) ||
			    (d->oy_base && !preview_span(h, d->oy_base, 0, 1)) ||
			    (d->oc_base && !preview_span(h, d->oc_base, 0, 1))) {
				c->bad_addr = 4;
				return -ERANGE;
			}
		}
	}
	return 0;
}

static int mfb_validate_msf(struct mfb_client *c, const struct mfb_msf_config *cfg)
{
	struct cam_heap *h = c->r->heap;
	u32 t;

	if (!cfg->tpipe_used || cfg->tpipe_used > MFB_MAX_TPIPES) {
		c->bad_addr = 11;
		return -EINVAL;
	}
	guard(mutex)(&h->map_lock);
	for (t = 0; t < cfg->tpipe_used; t++) {
		if (!cfg->cmdq_base[t] || !preview_span(h, cfg->cmdq_base[t], 0, 16)) {
			c->bad_addr = 12;
			return -ERANGE;
		}
		if (cfg->tdri_base[t] && !preview_span(h, cfg->tdri_base[t], 0, 16)) {
			c->bad_addr = 13;
			return -ERANGE;
		}
	}
	return 0;
}

static int mfb_hw_wait(void __iomem *sta_reg, u32 *last_sta)
{
	u32 val;
	int rc;

	rc = readl_poll_timeout(sta_reg, val, val & MFB_INT_ST, 5, 2000);
	if (rc)
		rc = readl_poll_timeout(sta_reg, val, val & MFB_INT_ST, 60, 498000);
	*last_sta = val;
	if (rc)
		return rc;
	writel(MFB_INT_ST, sta_reg);
	return 0;
}

static int mfb_hw_run_mss(struct mfb_client *c, const struct mfb_mss_config *cfg)
{
	void __iomem *regs = c->mss;
	u32 t;
	int rc;

	c->last_tpipe = cfg->tpipe_used;
	writel(cfg->cqlp_eng_en, regs + 0x604);
	for (t = 0; t < cfg->tpipe_used; t++) {
		if (readl(regs + 0x508) & MFB_INT_ST)
			writel(MFB_INT_ST, regs + 0x508);
		writel(cfg->cmdq_enable[t], regs + 0x504);
		writel(cfg->cmdq_base[t], regs + 0x500);
		writel(cfg->cqlp_cmd_num[t], regs + 0x600);
		writel(cfg->tdri_base[t], regs + 0x804);
		if (cfg->update_dma_en[t] == 1) {
			writel(cfg->dmas[t].iy_base, regs + 0xa00);
			writel(cfg->dmas[t].ic_base, regs + 0xa40);
			writel(cfg->dmas[t].oy_base, regs + 0x900);
			writel(cfg->dmas[t].oc_base, regs + 0x940);
		}
		writel(0x1, regs + 0x50c);
		rc = mfb_hw_wait(regs + 0x508, &c->last_mss_sta);
		if (rc) {
			c->mss_timeouts++;
			return rc;
		}
		c->mss_tiles++;
	}
	return 0;
}

static int mfb_hw_run_msf(struct mfb_client *c, const struct mfb_msf_config *cfg)
{
	void __iomem *regs = c->msf;
	u32 t;
	int rc;

	c->last_tpipe = cfg->tpipe_used;
	writel(cfg->cqlp_eng_en, regs + 0x7f4);
	for (t = 0; t < cfg->tpipe_used; t++) {
		if (readl(regs + 0x7c8) & MFB_INT_ST)
			writel(MFB_INT_ST, regs + 0x7c8);
		writel(cfg->cmdq_enable[t], regs + 0x7c4);
		writel(cfg->cmdq_base[t], regs + 0x7c0);
		writel(cfg->cqlp_cmd_num[t], regs + 0x7f0);
		writel(cfg->tdri_base[t], regs + 0x804);
		writel(0x1, regs + 0x7cc);
		rc = mfb_hw_wait(regs + 0x7c8, &c->last_msf_sta);
		if (rc) {
			c->msf_timeouts++;
			return rc;
		}
		c->msf_tiles++;
	}
	return 0;
}

static int mfb_do_mss_enque(struct mfb_file *f, void __user *data)
{
	struct mfb_client *c = f->c;
	struct mfb_mss_request req;
	struct mfb_mss_config *cfgs;
	unsigned long flags;
	u32 i;
	int rc = 0;

	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	if (!req.req_num || req.req_num > MFB_MAX_FRAMES || !req.configs || req.exec > 1)
		return -EINVAL;
	cfgs = kvcalloc(req.req_num, sizeof(*cfgs), GFP_KERNEL);
	if (!cfgs)
		return -ENOMEM;
	if (copy_from_user(cfgs, u64_to_user_ptr(req.configs), req.req_num * sizeof(*cfgs))) {
		kvfree(cfgs);
		return -EFAULT;
	}
	for (i = 0; i < req.req_num; i++) {
		rc = mfb_validate_mss(c, &cfgs[i]);
		if (rc) {
			kvfree(cfgs);
			return rc;
		}
	}
	mutex_lock(&c->mss_lock);
	if (!mfb_live(c)) {
		mutex_unlock(&c->mss_lock);
		kvfree(cfgs);
		return -EHOSTDOWN;
	}
	c->mss_busy = true;
	for (i = 0; i < req.req_num; i++) {
		rc = mfb_hw_run_mss(c, &cfgs[i]);
		if (rc)
			break;
	}
	c->mss_busy = false;
	mutex_unlock(&c->mss_lock);
	if (rc) {
		kvfree(cfgs);
		return rc;
	}
	spin_lock_irqsave(&f->lock, flags);
	if (f->mss_ring[f->mss_wr].frames) {
		spin_unlock_irqrestore(&f->lock, flags);
		kvfree(cfgs);
		return -EAGAIN;
	}
	f->mss_ring[f->mss_wr].frames = cfgs;
	f->mss_ring[f->mss_wr].count = req.req_num;
	f->mss_ring[f->mss_wr].exec = req.exec;
	f->mss_wr = (f->mss_wr + 1) % MFB_RING_SIZE;
	f->mss_done++;
	f->mss_status |= MFB_INT_ST;
	c->mss_enques++;
	spin_unlock_irqrestore(&f->lock, flags);
	wake_up_interruptible_all(&c->wq);
	return 0;
}

static int mfb_do_msf_enque(struct mfb_file *f, void __user *data)
{
	struct mfb_client *c = f->c;
	struct mfb_msf_request req;
	struct mfb_msf_config *cfgs;
	unsigned long flags;
	u32 i;
	int rc = 0;

	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	if (!req.req_num || req.req_num > MFB_MAX_FRAMES || !req.configs || req.exec > 1)
		return -EINVAL;
	cfgs = kvcalloc(req.req_num, sizeof(*cfgs), GFP_KERNEL);
	if (!cfgs)
		return -ENOMEM;
	if (copy_from_user(cfgs, u64_to_user_ptr(req.configs), req.req_num * sizeof(*cfgs))) {
		kvfree(cfgs);
		return -EFAULT;
	}
	for (i = 0; i < req.req_num; i++) {
		rc = mfb_validate_msf(c, &cfgs[i]);
		if (rc) {
			kvfree(cfgs);
			return rc;
		}
	}
	mutex_lock(&c->msf_lock);
	if (!mfb_live(c)) {
		mutex_unlock(&c->msf_lock);
		kvfree(cfgs);
		return -EHOSTDOWN;
	}
	c->msf_busy = true;
	for (i = 0; i < req.req_num; i++) {
		rc = mfb_hw_run_msf(c, &cfgs[i]);
		if (rc)
			break;
	}
	c->msf_busy = false;
	mutex_unlock(&c->msf_lock);
	if (rc) {
		kvfree(cfgs);
		return rc;
	}
	spin_lock_irqsave(&f->lock, flags);
	if (f->msf_ring[f->msf_wr].frames) {
		spin_unlock_irqrestore(&f->lock, flags);
		kvfree(cfgs);
		return -EAGAIN;
	}
	f->msf_ring[f->msf_wr].frames = cfgs;
	f->msf_ring[f->msf_wr].count = req.req_num;
	f->msf_ring[f->msf_wr].exec = req.exec;
	f->msf_wr = (f->msf_wr + 1) % MFB_RING_SIZE;
	f->msf_done++;
	f->msf_status |= MFB_INT_ST;
	c->msf_enques++;
	spin_unlock_irqrestore(&f->lock, flags);
	wake_up_interruptible_all(&c->wq);
	return 0;
}

static int mfb_do_mss_deque(struct mfb_file *f, void __user *data)
{
	struct mfb_client *c = f->c;
	struct mfb_mss_request req;
	struct mfb_mss_config *cfgs = NULL;
	unsigned long flags;
	u32 count = 0;

	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	if (!req.configs)
		return -EFAULT;
	spin_lock_irqsave(&f->lock, flags);
	if (f->mss_ring[f->mss_rd].frames) {
		cfgs = f->mss_ring[f->mss_rd].frames;
		count = f->mss_ring[f->mss_rd].count;
		f->mss_ring[f->mss_rd].frames = NULL;
		f->mss_ring[f->mss_rd].count = 0;
		f->mss_rd = (f->mss_rd + 1) % MFB_RING_SIZE;
		c->mss_deques++;
	}
	spin_unlock_irqrestore(&f->lock, flags);
	if (cfgs) {
		int rc = copy_to_user(u64_to_user_ptr(req.configs), cfgs, count * sizeof(*cfgs));

		kvfree(cfgs);
		if (rc)
			return -EFAULT;
	}
	req.req_num = count;
	if (copy_to_user(data, &req, sizeof(req)))
		return -EFAULT;
	return 0;
}

static int mfb_do_msf_deque(struct mfb_file *f, void __user *data)
{
	struct mfb_client *c = f->c;
	struct mfb_msf_request req;
	struct mfb_msf_config *cfgs = NULL;
	unsigned long flags;
	u32 count = 0;

	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	if (!req.configs)
		return -EFAULT;
	spin_lock_irqsave(&f->lock, flags);
	if (f->msf_ring[f->msf_rd].frames) {
		cfgs = f->msf_ring[f->msf_rd].frames;
		count = f->msf_ring[f->msf_rd].count;
		f->msf_ring[f->msf_rd].frames = NULL;
		f->msf_ring[f->msf_rd].count = 0;
		f->msf_rd = (f->msf_rd + 1) % MFB_RING_SIZE;
		c->msf_deques++;
	}
	spin_unlock_irqrestore(&f->lock, flags);
	if (cfgs) {
		int rc = copy_to_user(u64_to_user_ptr(req.configs), cfgs, count * sizeof(*cfgs));

		kvfree(cfgs);
		if (rc)
			return -EFAULT;
	}
	req.req_num = count;
	if (copy_to_user(data, &req, sizeof(req)))
		return -EFAULT;
	return 0;
}

static int mfb_do_wait_irq(struct mfb_file *f, bool is_msf, void __user *data)
{
	struct mfb_client *c = f->c;
	struct mfb_wait_irq w;
	u32 *status_p = is_msf ? &f->msf_status : &f->mss_status;
	u32 *done_p = is_msf ? &f->msf_done : &f->mss_done;
	unsigned long flags;
	long rem;

	if (copy_from_user(&w, data, sizeof(w)))
		return -EFAULT;
	if (w.type >= MFB_IRQ_TYPE_AMOUNT)
		return -EFAULT;
	if (w.clear == MFB_IRQ_CLEAR_STATUS) {
		spin_lock_irqsave(&f->lock, flags);
		*status_p &= ~w.status;
		spin_unlock_irqrestore(&f->lock, flags);
		return 0;
	}
	if (w.clear == MFB_IRQ_CLEAR_WAIT || w.clear == MFB_IRQ_CLEAR_ALL) {
		spin_lock_irqsave(&f->lock, flags);
		if (w.clear == MFB_IRQ_CLEAR_ALL) {
			*status_p = 0;
			*done_p = 0;
		} else {
			*status_p &= ~w.status;
			if (w.status & MFB_INT_ST)
				*done_p = 0;
		}
		spin_unlock_irqrestore(&f->lock, flags);
	}
	rem = wait_event_interruptible_timeout(
		c->wq,
		(READ_ONCE(*status_p) & (w.status ?: MFB_INT_ST)) ||
		!READ_ONCE(c->enabled),
		msecs_to_jiffies(clamp_t(u32, w.timeout, 1U, 10000U)));
	if (rem < 0)
		return -ERESTARTSYS;
	if (!READ_ONCE(c->enabled))
		return -EHOSTDOWN;
	spin_lock_irqsave(&f->lock, flags);
	if (!(*status_p & (w.status ?: MFB_INT_ST))) {
		if (is_msf)
			c->msf_timeouts++;
		else
			c->mss_timeouts++;
		spin_unlock_irqrestore(&f->lock, flags);
		return -EFAULT;
	}
	if (w.clear == MFB_IRQ_WAIT_CLEAR) {
		if (*done_p)
			(*done_p)--;
		if (!*done_p)
			*status_p &= ~MFB_INT_ST;
	}
	if (is_msf)
		c->msf_waits++;
	else
		c->mss_waits++;
	spin_unlock_irqrestore(&f->lock, flags);
	w.status = MFB_INT_ST;
	w.user_key = 1;
	w.pid = f->id;
	if (copy_to_user(data, &w, sizeof(w)))
		return -EFAULT;
	return 0;
}

static int mfb_do_clear_irq(struct mfb_file *f, bool is_msf, void __user *data)
{
	struct mfb_clear_irq cl;
	u32 *status_p = is_msf ? &f->msf_status : &f->mss_status;
	u32 *done_p = is_msf ? &f->msf_done : &f->mss_done;
	unsigned long flags;

	if (copy_from_user(&cl, data, sizeof(cl)))
		return -EFAULT;
	if (cl.type >= MFB_IRQ_TYPE_AMOUNT)
		return -EFAULT;
	spin_lock_irqsave(&f->lock, flags);
	*status_p &= ~cl.status;
	if (cl.status & MFB_INT_ST)
		*done_p = 0;
	spin_unlock_irqrestore(&f->lock, flags);
	return 0;
}

static int mfb_do_read_reg(struct mfb_client *c, bool is_msf, void __user *data)
{
	struct mfb_reg_io io;
	struct mfb_reg_struct *regs;
	void __iomem *base = is_msf ? c->msf : c->mss;
	u32 i;

	if (copy_from_user(&io, data, sizeof(io)))
		return -EFAULT;
	if (!io.data || !io.count || io.count > 1024)
		return -EFAULT;
	regs = kvcalloc(io.count, sizeof(*regs), GFP_KERNEL);
	if (!regs)
		return -ENOMEM;
	if (copy_from_user(regs, u64_to_user_ptr(io.data), io.count * sizeof(*regs))) {
		kvfree(regs);
		return -EFAULT;
	}
	if (!mfb_live(c)) {
		kvfree(regs);
		return -EHOSTDOWN;
	}
	for (i = 0; i < io.count; i++) {
		if (regs[i].addr < 0x1000 && !(regs[i].addr & 3))
			regs[i].val = readl(base + regs[i].addr);
		else
			regs[i].val = 0;
	}
	c->reads += io.count;
	if (copy_to_user(u64_to_user_ptr(io.data), regs, io.count * sizeof(*regs))) {
		kvfree(regs);
		return -EFAULT;
	}
	kvfree(regs);
	return 0;
}

static int mfb_quiesce(struct mfb_client *c)
{
	if (!c)
		return 0;
	WRITE_ONCE(c->enabled, false);
	wake_up_interruptible_all(&c->wq);
	mutex_lock(&c->mss_lock);
	mutex_unlock(&c->mss_lock);
	mutex_lock(&c->msf_lock);
	mutex_unlock(&c->msf_lock);
	if (c->mss_busy || c->msf_busy) {
		c->r->cam->fault = true;
		return -EBUSY;
	}
	return 0;
}

static int mfb_open(struct inode *inode, struct file *file)
{
	struct mfb_client *c = container_of(file->private_data, struct mfb_client, misc);
	struct mfb_file *f;

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&c->r->cam->lock);
	if (!mfb_live(c))
		return -EHOSTDOWN;
	if (c->users >= 32)
		return -EMFILE;
	f = kzalloc(sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;
	f->c = c;
	spin_lock_init(&f->lock);
	f->id = c->opens;
	c->users++;
	c->opens++;
	file->private_data = f;
	return 0;
}

static int mfb_release(struct inode *inode, struct file *file)
{
	struct mfb_file *f = file->private_data;
	struct mfb_client *c = f->c;
	u32 i;

	for (i = 0; i < MFB_RING_SIZE; i++) {
		kvfree(f->mss_ring[i].frames);
		kvfree(f->msf_ring[i].frames);
	}
	kfree(f);
	guard(mutex)(&c->r->cam->lock);
	if (c->users)
		c->users--;
	return 0;
}

static long mfb_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct mfb_file *f = file->private_data;
	struct mfb_client *c = f->c;
	void __user *data = (void __user *)arg;
	u32 nr = _IOC_NR(cmd);
	int rc;

	if (_IOC_TYPE(cmd) == MFB_MAGIC && nr < 64)
		c->requests |= BIT_ULL(nr);
	switch (cmd) {
	case MFB_IOC_MSS_RESET:
	case MFB_IOC_MSF_RESET:
		if (!mfb_live(c))
			return -EHOSTDOWN;
		c->resets++;
		rc = 0;
		break;
	case MFB_IOC_MSS_DUMP_REG:
	case MFB_IOC_MSF_DUMP_REG:
	case MFB_IOC_MSS_DUMP_ISR_LOG:
	case MFB_IOC_MSF_DUMP_ISR_LOG:
		rc = 0;
		break;
	case MFB_IOC_MSS_READ_REG:
		rc = mfb_do_read_reg(c, false, data);
		break;
	case MFB_IOC_MSF_READ_REG:
		rc = mfb_do_read_reg(c, true, data);
		break;
	case MFB_IOC_MSS_WRITE_REG:
	case MFB_IOC_MSF_WRITE_REG:
		c->writes_blocked++;
		rc = -EPERM;
		break;
	case MFB_IOC_MSS_ENQUE_REQ:
		rc = mfb_do_mss_enque(f, data);
		break;
	case MFB_IOC_MSF_ENQUE_REQ:
		rc = mfb_do_msf_enque(f, data);
		break;
	case MFB_IOC_MSS_DEQUE_REQ:
		rc = mfb_do_mss_deque(f, data);
		break;
	case MFB_IOC_MSF_DEQUE_REQ:
		rc = mfb_do_msf_deque(f, data);
		break;
	case MFB_IOC_MSS_WAIT_IRQ:
		rc = mfb_do_wait_irq(f, false, data);
		break;
	case MFB_IOC_MSF_WAIT_IRQ:
		rc = mfb_do_wait_irq(f, true, data);
		break;
	case MFB_IOC_MSS_CLEAR_IRQ:
		rc = mfb_do_clear_irq(f, false, data);
		break;
	case MFB_IOC_MSF_CLEAR_IRQ:
		rc = mfb_do_clear_irq(f, true, data);
		break;
	default:
		rc = -ENOTTY;
		break;
	}
	if (rc && rc != -ERESTARTSYS) {
		c->errors++;
		c->last = rc;
	}
	return rc;
}

static const struct file_operations mfb_ops = {
	.owner = THIS_MODULE,
	.open = mfb_open,
	.release = mfb_release,
	.unlocked_ioctl = mfb_ioctl,
};

static int mfb_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct mfb_client *c;
	int rc;

	BUILD_BUG_ON(sizeof(struct mfb_reg_struct) != 12);
	BUILD_BUG_ON(sizeof(struct mfb_reg_io) != 16);
	BUILD_BUG_ON(sizeof(struct mfb_wait_irq) != 28);
	BUILD_BUG_ON(sizeof(struct mfb_clear_irq) != 12);
	BUILD_BUG_ON(sizeof(struct mfb_mss_dma) != 16);
	BUILD_BUG_ON(sizeof(struct mfb_mss_config) != 2320);
	BUILD_BUG_ON(sizeof(struct mfb_msf_config) != 1552);
	BUILD_BUG_ON(sizeof(struct mfb_mss_request) != 24);
	BUILD_BUG_ON(sizeof(struct mfb_msf_request) != 24);
	if (!r->link || !r->link->unit[32] || !r->link->unit[33])
		return -ENODEV;
	c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	c->r = r;
	c->msf = r->link->unit[32];
	c->mss = r->link->unit[33];
	mutex_init(&c->mss_lock);
	mutex_init(&c->msf_lock);
	init_waitqueue_head(&c->wq);
	c->misc = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "camera-mfb",
		.fops = &mfb_ops, .parent = dev, .mode = 0600 };
	rc = misc_register(&c->misc);
	if (rc)
		return rc;
	r->mfb = c;
	return devm_add_action_or_reset(dev, receiver_drop, &c->misc);
}

static int mfb_stats(struct receiver *r, char *buf, int n)
{
	struct mfb_client *c = r->mfb;

	if (!c)
		return 0;
	return sysfs_emit_at(buf, n,
			     "mfb_enabled=%u opens=%u users=%u resets=%u reads=%u wblk=%u "
			     "mss_enq=%u mss_deq=%u mss_wait=%u mss_tiles=%u mss_to=%u mss_sta=%x "
			     "msf_enq=%u msf_deq=%u msf_wait=%u msf_tiles=%u msf_to=%u msf_sta=%x "
			     "tpipe=%u errors=%u bad=%u last=%d requests=%llx\n",
			     READ_ONCE(c->enabled), c->opens, c->users, c->resets, c->reads,
			     c->writes_blocked, c->mss_enques, c->mss_deques, c->mss_waits,
			     c->mss_tiles, c->mss_timeouts, c->last_mss_sta, c->msf_enques,
			     c->msf_deques, c->msf_waits, c->msf_tiles, c->msf_timeouts,
			     c->last_msf_sta, c->last_tpipe, c->errors, c->bad_addr, c->last,
			     c->requests);
}
#endif
