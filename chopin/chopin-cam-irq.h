/* SPDX-License-Identifier: GPL-2.0-only */
/* MT6893 ISP6s. Eleven level interrupts share the lifetime of the camera
 * power vote. Capture and clear status by reading each status register
 * once, in the same order as the paired driver.
 */
#ifndef CHOPIN_CAM_IRQ_H
#define CHOPIN_CAM_IRQ_H
#include <linux/interrupt.h>
#include <linux/pm_wakeup.h>
#include "chopin-cam-event.h"

#define K10A_CAMSV_GATES GENMASK(12, 9)
#define K10A_ISP_GATES (K10A_CAMSV_GATES | BIT(3)) /* shared camera LARB15 */
#define K10A_ISP_LINES 11
#define K10A_ISP_MASK GENMASK(10, 0)

struct isp_source {
	void __iomem *base;
	int irq;
	bool sv;
	u32 events, empty, status[6];
	u32 frames, completed, dma_errors;
	struct isp_event_queue queue;
};

struct isp_interrupts {
	struct isp_source source[K10A_ISP_LINES];
	struct wakeup_source *wake;
	u32 installed, idle, active, enabled, observed, closed, cg, unexpected;
	u32 resets, reset_mask, stage, votes, calls, maps;
	u32 sv_module, sv_tg, sv_vf, sv_state, sv_dma, sv_irq;
	u32 target, phase, before, trigger, ack, after, final, dma_status;
	u32 ccu, camtm, control;
	u32 drained_vf, drained_tg, busy, masked;
	u32 pre_vf, pre_idle, pre_busy, pre_state, pre_after;
	u32 rejected_tg, rejected_dma, rejected_vf, rejected_mode, rejected_state;
	u32 prepared;
	u32 vf_stop, vf_idle, vf_timeout, latched;
	u32 dma_clear, frame_done, sof_count, raw_faults, raw_irqs;
	bool access;
	unsigned int keys;
	char names[ISP6S_KEYS][32];
	bool checked;
	int last;
};

static irqreturn_t isp_legacy_irq(int irq, void *data)
{
	struct isp_source *p = data;
	u32 status;

	if (p->sv) {
		p->status[0] = readl(p->base + 0x01c);
		status = p->status[0];
	} else {
		p->status[0] = readl(p->base + 0x104);
		p->status[1] = readl(p->base + 0x114);
		p->status[5] = readl(p->base + 0x154);
		p->status[2] = readl(p->base + 0x124);
		p->status[3] = readl(p->base + 0x134);
		p->status[4] = readl(p->base + 0x144);
		status = p->status[0] | p->status[1] | p->status[2] |
			 p->status[3] | p->status[4] | p->status[5];
	}
	if (!status)
		p->empty++;
	if (!p->sv) {
		if (p->status[0] & BIT(6))
			p->frames++;
		if (p->status[0] & BIT(16))
			p->completed++;
		if (p->status[0] & BIT(23))
			p->dma_errors++;
	}
	p->events++;
	isp_event_post(&p->queue, p->status[0], p->sv ? 0 : p->status[1], p->sv);
	return IRQ_HANDLED;
}

static void isp_drop_wake(void *data)
{
	wakeup_source_unregister(data);
}

static int isp_irq_setup(struct receiver *r)
{
	static const char *const names[] = {
		"cam1", "cam2", "cam3", "camsv1", "camsv2", "camsv3", "camsv4",
		"camsv5", "camsv6", "camsv7", "camsv8"
	};
	struct device *dev = r->cam->dev;
	struct platform_device *pdev = to_platform_device(dev);
	struct isp_interrupts *hw;
	unsigned int i;
	int rc;

	BUILD_BUG_ON(ARRAY_SIZE(names) != K10A_ISP_LINES);
	hw = devm_kzalloc(dev, sizeof(*hw), GFP_KERNEL);
	if (!hw)
		return -ENOMEM;
	hw->wake = wakeup_source_register(dev, "chopin-camera-isp");
	if (!hw->wake)
		return -ENOMEM;
	rc = devm_add_action_or_reset(dev, isp_drop_wake, hw->wake);
	if (rc)
		return rc;
	r->irq = hw;
	for (i = 0; i < ARRAY_SIZE(hw->source); ++i) {
		struct isp_source *p = &hw->source[i];

		p->sv = i >= 3;
		if (p->sv)
			p->base = devm_ioremap(dev, 0x1a090000 + (i - 3) * SZ_4K, SZ_4K);
		else
			p->base = r->raw->pipe[i].core;
		if (!p->base)
			return -ENOMEM;
		p->irq = platform_get_irq(pdev, i);
		if (p->irq < 0)
			return p->irq;
		rc = devm_request_irq(dev, p->irq, isp_legacy_irq, IRQF_NO_AUTOEN |
				      IRQF_NO_THREAD | IRQF_TRIGGER_HIGH, names[i], p);
		if (rc)
			return rc;
		hw->installed |= BIT(i);
	}
	return 0;
}

static bool isp_tg_idle(struct isp_source *p)
{
	unsigned int offset = p->sv ? 0x130 : 0x1f00;
	void __iomem *tg = p->base + offset;

	return !((readl(tg) | readl(tg + 4)) & 1) &&
	       ((readl(tg + 0x3c) >> 8) & 0x3f) <= 1;
}

static bool isp_source_idle(struct isp_source *p)
{
	if (!isp_tg_idle(p))
		return false;
	if (p->sv)
		/* ISP6s CAMSV MODULE_EN also carries non-DMA functions.
		 * The paired viewfinder code tests only IMGO at bit 4.
		 */
		return !(readl(p->base + 0x10) & BIT(4));
	return !readl(p->base + 0x14) && !readl(p->base + 0x18);
}

/* The TG needs a final frame boundary to latch viewfinder-off. Do this
 * while the sensor still provides VS, even when the HAL has died. No
 * reset, clock change or mapping release until the last file is gone.
 */
static void isp_stop_input(struct receiver *r)
{
	struct isp_interrupts *hw = r->irq;
	int i;

	if (!hw || !hw->access || hw->active != K10A_ISP_MASK || r->cam->fault ||
	    !r->mdp || !display_bus_ready(r->mdp) || (readl(r->cg) & K10A_ISP_GATES))
		return;
	for (i = 0; i < 3; i++) {
		void __iomem *tg = hw->source[i].base + 0x1f00;
		u32 vf = readl(tg + 4);
		u32 state = (readl(tg + 0x3c) >> 8) & 0x3f;
		u32 value;
		int rc;

		if (!(vf & BIT(0)) && state <= 1)
			continue;
		hw->pre_state = state;
		if (vf & BIT(0)) {
			writel(vf & ~BIT(0), tg + 4);
			hw->pre_vf |= BIT(i);
		}
		rc = readl_poll_timeout(tg + 0x3c, value, ((value >> 8) & 0x3f) <= 1,
					30, 256000);
		hw->pre_after = (value >> 8) & 0x3f;
		if (rc || (readl(tg + 4) & BIT(0)))
			hw->pre_busy |= BIT(i);
		else
			hw->pre_idle |= BIT(i);
	}
}

static int isp_vf_drain(struct isp_interrupts *hw, u32 id)
{
	struct isp_source *p;
	void __iomem *tg;
	u32 val;
	int rc;

	if (id >= 3 || !hw->access || !(hw->active & BIT(id)))
		return -EHOSTDOWN;
	p = hw->source + id;
	tg = p->base + 0x1f00;
	if (readl(tg + 4) & 1)
		return -EBUSY;
	/* Keep the caller in VF-off until VS, before it clears CMOS_EN.
	 * The AP sensor can then enter standby without losing the edge.
	 */
	hw->vf_stop |= BIT(id);
	rc = readl_poll_timeout(tg + 0x3c, val, ((val >> 8) & 0x3f) <= 1, 30, 256000);
	if (rc)
		hw->vf_timeout |= BIT(id);
	else
		hw->vf_idle |= BIT(id);
	return rc;
}

/* The HAL programs TG mode before resetting the RAW pipeline. Only
 * allow that handoff with an idle TG, no VF and DMA disabled.
 */
static bool isp_prepared(struct isp_source *p)
{
	void __iomem *tg = p->base + 0x1f00;

	return !p->sv && (readl(tg) & 1) && !(readl(tg + 4) & 1) &&
	       ((readl(tg + 0x3c) >> 8) & 0x3f) <= 1 &&
	       !readl(p->base + 0x14) && !readl(p->base + 0x18);
}

/* Both legacy drivers wait for SW_CTL bit 1, then pulse bit 2. Only
 * bits 0 and 2 are commands. Bit 1 may still report ready on release.
 */
static int isp_reset_source(struct isp_interrupts *hw, unsigned int id, bool stop)
{
	struct isp_source *p;
	void __iomem *ctl, *tg;
	u32 val, done;
	bool ready = false;
	bool latched;
	int rc;

	if (id >= ARRAY_SIZE(hw->source))
		return -EINVAL;
	p = hw->source + id;
	tg = p->base + (p->sv ? 0x130 : 0x1f00);
	/* If the HAL already disabled both CMOS and VF, TG can retain
	 * state 2 indefinitely. Only request the paired SW_CTL handshake
	 * for an explicitly stopped RAW stream with no live input. Still
	 * require hardware acknowledgement and true idle after the pulse.
	 */
	latched = !p->sv && (hw->vf_stop & BIT(id)) && !(readl(tg) & 1) &&
		  !(readl(tg + 4) & 1) && ((readl(tg + 0x3c) >> 8) & 0x3f) == 2;
	if (stop || (readl(tg + 4) & BIT(0))) {
		/* A dead or aborted provider can leave the viewfinder enabled.
		 * Stop future frames first and wait for the TG to drain before
		 * issuing the hardware DMA reset handshake.
		 */
		val = readl(tg + 4);
		if (val & BIT(0)) {
			writel(val & ~BIT(0), tg + 4);
			hw->drained_vf |= BIT(id);
		}
		rc = 0;
		if (!latched)
			rc = readl_poll_timeout(tg + 0x3c, val,
						((val >> 8) & 0x3f) <= 1, 20, 256000);
		if (rc || (readl(tg + 4) & BIT(0))) {
			hw->busy |= BIT(id);
			return rc ?: -EBUSY;
		}
	}
	if (!stop) {
		if (hw->access && hw->active == K10A_ISP_MASK && !p->sv &&
		    (readl(tg) & 1) && !(readl(tg + 4) & 1) &&
		    ((readl(tg + 0x3c) >> 8) & 0x3f) <= 1) {
			/* HAL may request HW reset with TG_SEN_MODE=1 and stale
			 * DMA_EN bits from an aborted session; once VF is off and
			 * TG is idle, let SW_CTL reset and clear stale DMA_EN.
			 */
			ready = true;
		} else if (!latched && !isp_tg_idle(p)) {
			hw->rejected_tg |= BIT(id);
			hw->rejected_mode = readl(tg) & 1;
			hw->rejected_vf = readl(tg + 4) & 1;
			hw->rejected_state = (readl(tg + 0x3c) >> 8) & 0x3f;
			return -EBUSY;
		}
	}
	ctl = p->base + (p->sv ? 0x20 : 0x7c);
	done = p->sv ? 3 : 2;
	hw->target = id;
	hw->phase = 1;
	hw->before = readl(ctl);
	hw->after = hw->final = 0;
	writel(0, ctl);
	readl(ctl);
	writel(1, ctl);
	hw->trigger = readl(ctl);
	rc = readl_poll_timeout(ctl, val, (val & done) == done, 5, 5000);
	hw->ack = val;
	hw->dma_status = readl(p->base + (p->sv ? 0x400 : 0x4000));
	if (latched) {
		hw->latched |= BIT(id);
		if (!rc && ((readl(tg) | readl(tg + 4)) & 1))
			rc = -EBUSY;
	}
	if (!rc) {
		hw->phase = 2;
		writel(4, ctl);
		hw->after = readl(ctl);
	}
	writel(0, ctl);
	hw->final = readl(ctl);
	if (rc)
		return rc;
	rc = readl_poll_timeout(ctl, val, !(val & 5), 5, 5000);
	hw->final = val;
	if (!rc && !(readl(tg + 4) & BIT(0)) && ((readl(tg + 0x3c) >> 8) & 0x3f) <= 1) {
		if (stop || (!p->sv && (hw->vf_stop & BIT(id)) && isp_tg_idle(p) &&
			     hw->dma_status == 0x2fffffff)) {
			val = readl(tg);
			if (val & BIT(0)) {
				writel(val & ~BIT(0), tg);
				hw->drained_tg |= BIT(id);
			}
			if (!isp_tg_idle(p))
				return -EBUSY;
		}
		/* SW_CTL acknowledges that the DMA reset is complete. Clear any
		 * retained outer DMA enable mask now that VF is off and TG is idle.
		 */
		if (p->sv) {
			val = readl(p->base + 0x10);
			if (val & BIT(4)) {
				writel(val & ~BIT(4), p->base + 0x10);
				hw->dma_clear |= BIT(id);
			}
		} else if (readl(p->base + 0x14) || readl(p->base + 0x18)) {
			writel(0, p->base + 0x14);
			writel(0, p->base + 0x18);
			hw->dma_clear |= BIT(id);
		}
	}
	if (rc)
		return rc;
	if (!isp_source_idle(p) && !(ready && isp_prepared(p))) {
		if (!stop)
			hw->rejected_dma |= BIT(id);
		return -EBUSY;
	}
	hw->phase = 0;
	if (ready)
		hw->prepared++;
	hw->resets++;
	hw->reset_mask |= BIT(id);
	return 0;
}

static int isp_idle_reset(struct isp_interrupts *hw, unsigned int id)
{
	return isp_reset_source(hw, id, false);
}

static u32 isp_pending_enable(struct isp_source *p)
{
	int i;
	u32 mask = 0;

	if (p->sv)
		return readl(p->base + 0x18);
	for (i = 0; i < 6; i++)
		mask |= readl(p->base + 0x100 + i * 0x10);
	return mask;
}

static void isp_wake_end(struct isp_interrupts *hw)
{
	if (hw->votes) {
		hw->votes = 0;
		__pm_relax(hw->wake);
	}
}

static int isp_wake_change(struct isp_interrupts *hw, u32 on)
{
	if (on > 1)
		return -EINVAL;
	if (on) {
		if (hw->votes >= 4096)
			return -EOVERFLOW;
		if (!hw->votes++)
			__pm_stay_awake(hw->wake);
	} else if (hw->votes && !--hw->votes) {
		__pm_relax(hw->wake);
	}
	hw->calls++;
	return 0;
}

static int isp_irq_close(struct receiver *r)
{
	struct isp_interrupts *hw = r->irq;
	int i, rc;

	if (r->isp_users || r->held)
		return -EBUSY;
	isp_wake_end(hw);
	/* disable_irq() synchronizes handlers before removing power. */
	for (i = K10A_ISP_LINES - 1; i >= 0; --i) {
		struct isp_source *p = hw->source + i;

		if (!(hw->active & BIT(i)))
			continue;
		disable_irq(p->irq);
		hw->active &= ~BIT(i);
		if (!p->sv) {
			hw->raw_irqs += p->events;
			hw->sof_count += p->frames;
			hw->frame_done += p->completed;
			hw->raw_faults += p->dma_errors;
		}
		if (p->events)
			hw->observed |= BIT(i);
		hw->unexpected += p->empty;
	}
	if (hw->access) {
		/* Do not release the DMA buffers beneath a running writer. */
		if (!display_bus_ready(r->mdp) || (readl(r->cg) & K10A_ISP_GATES))
			goto fault;
		for (i = K10A_ISP_LINES - 1; i >= 0; --i) {
			struct isp_source *p = hw->source + i;
			int j;

			hw->stage = 120 + i;
			rc = isp_reset_source(hw, i, true);
			if (rc)
				goto fault;
			/* The provider can leave RAW interrupt masks enabled
			 * after a reset. All IRQs and mappings have stopped.
			 */
			if (isp_pending_enable(p)) {
				if (p->sv)
					writel(0, p->base + 0x18);
				else
					for (j = 0; j < 6; j++)
						writel(0, p->base + 0x100 + j * 0x10);
				if (isp_pending_enable(p))
					goto fault;
				hw->masked |= BIT(i);
			}
			hw->closed |= BIT(i);
		}
		hw->access = false;
		hw->stage = 0;
	}
	rc = raw_clk(r->cg, hw->cg, false);
	if (rc)
		goto fault;
	hw->cg = 0;
	return 0;
fault:
	r->cam->fault = true;
	hw->last = -EIO;
	return -EIO;
}

static int isp_irq_open(struct receiver *r, bool test)
{
	struct isp_interrupts *hw = r->irq;
	int i, rc;

	if (!hw || hw->installed != K10A_ISP_MASK || hw->active || hw->access ||
	    (!hw->checked && !test) || r->raw->endpoints != 15 || raw_display_check(r->raw, true))
		return -EHOSTDOWN;
	hw->stage = 1;
	hw->keys = 1;
	memset(hw->names, 0, sizeof(hw->names));
	hw->closed = hw->idle = hw->enabled = hw->observed = hw->reset_mask = 0;
	hw->drained_tg = hw->drained_vf = hw->busy = hw->masked = hw->dma_clear = 0;
	hw->pre_vf = hw->pre_idle = hw->pre_busy = hw->pre_state = hw->pre_after = 0;
	hw->vf_stop = hw->vf_idle = hw->vf_timeout = hw->latched = 0;
	hw->sv_module = hw->sv_tg = hw->sv_vf = hw->sv_state = hw->sv_dma = hw->sv_irq = 0;
	hw->cg = readl(r->cg) & K10A_ISP_GATES;
	rc = raw_clk(r->cg, hw->cg, true);
	if (rc)
		goto unwind;
	hw->control = readl(r->cg);
	if (regmap_read(r->cam->top, 0x30, &hw->ccu) ||
	    regmap_read(r->cam->top, 0xf0, &hw->camtm)) {
		rc = -EIO;
		goto unwind;
	}
	hw->ccu = (hw->ccu >> 24) & 0x8f;
	hw->camtm = (hw->camtm >> 16) & 0x83;
	for (i = 0; i < K10A_ISP_LINES; ++i) {
		struct isp_source *p = hw->source + i;

		hw->stage = 10 + i;
		p->events = p->empty = 0;
		p->frames = p->completed = p->dma_errors = 0;
		isp_event_init(&p->queue);
		if (p->sv) {
			u32 mod = readl(p->base + 0x10);
			u32 state = readl(p->base + 0x16c) >> 8 & 0x3f;

			hw->sv_module |= mod;
			hw->sv_dma |= !!(mod & BIT(4)) << (i - 3);
			hw->sv_tg |= (readl(p->base + 0x130) & 1) << (i - 3);
			hw->sv_vf |= (readl(p->base + 0x134) & 1) << (i - 3);
			hw->sv_state |= state;
			hw->sv_irq |= readl(p->base + 0x18);
		}
		if (isp_source_idle(p))
			hw->idle |= BIT(i);
		if (isp_pending_enable(p))
			hw->enabled |= BIT(i);
	}
	if (hw->enabled || hw->idle != K10A_ISP_MASK) {
		rc = -EBUSY;
		goto unwind;
	}
	if (test) {
		/* Match the board shutdown order, video before full RAW. */
		for (i = 0; i < K10A_ISP_LINES; ++i) {
			int id = (i + 3) % K10A_ISP_LINES;

			hw->stage = 30 + id;
			rc = isp_idle_reset(hw, id);
			if (rc)
				goto unwind;
		}
	}
	for (i = 0; i < K10A_ISP_LINES; ++i) {
		hw->stage = 50 + i;
		enable_irq(hw->source[i].irq);
		hw->active |= BIT(i);
	}
	if (!test)
		hw->access = true;
	hw->stage = 80;
	return 0;
unwind:
	return isp_irq_close(r) ?: rc;
}

static int isp_irq_trial(struct receiver *r)
{
	struct isp_interrupts *hw = r->irq;
	int rc;

	if (!hw || !r->raw->routes_ok || hw->checked || r->held || r->armed ||
	    r->cam->fault || READ_ONCE(r->heap->map_count) ||
	    (!r->heap->online && atomic_read(&r->heap->clients)))
		return -EBUSY;
	rc = raw_session_start(r->raw, false);
	if (rc)
		return rc;
	rc = isp_irq_open(r, true);
	if (!rc) {
		usleep_range(3000, 4000);
		rc = isp_irq_close(r);
		if (hw->observed && !rc)
			rc = -EIO;
	}
	if (!r->cam->fault)
		rc = raw_session_stop(r->raw) ?: rc;
	hw->last = rc;
	if (!rc) {
		hw->checked = true;
		hw->stage = 0;
	}
	return rc;
}

static int isp_irq_stats(struct receiver *r, char *buf, int n)
{
	struct isp_interrupts *hw = r->irq;
	int written;

	if (!hw)
		return 0;
	written = sysfs_emit_at(buf, n, "isp_irq=%x checked=%u stage=%u last=%d idle_mask=%x enabled_mask=%x active=%x events=%x empty=%u\n",
				hw->installed, hw->checked, hw->stage, hw->last, hw->idle, hw->enabled,
				hw->active, hw->observed, hw->unexpected);
	written += sysfs_emit_at(buf, n + written, "isp_sv=%x tg=%x vf=%x state=%x dma=%x irq=%x\n",
				 hw->sv_module, hw->sv_tg, hw->sv_vf, hw->sv_state, hw->sv_dma, hw->sv_irq);
	written += sysfs_emit_at(buf, n + written, "isp_reset=%u phase=%u before=%x trigger=%x ack=%x after=%x final=%x status=%x control=%x ccu=%x camtm=%x\n",
				 hw->target, hw->phase, hw->before, hw->trigger, hw->ack, hw->after,
				 hw->final, hw->dma_status, hw->control, hw->ccu, hw->camtm);
	written += sysfs_emit_at(buf, n + written, "isp_drain=%x tg=%x busy=%x masked=%x\n",
				 hw->drained_vf, hw->drained_tg, hw->busy, hw->masked);
	written += sysfs_emit_at(buf, n + written, "isp_pre=%u idle=%u busy=%u before=%u after=%u vf_stop=%u vf_idle=%u timeout=%u latched=%u\n",
				 hw->pre_vf, hw->pre_idle, hw->pre_busy, hw->pre_state, hw->pre_after,
				 hw->vf_stop, hw->vf_idle, hw->vf_timeout, hw->latched);
	written += sysfs_emit_at(buf, n + written, "isp_busy=%u post_reset=%u mode=%u vf=%u state=%u prepared=%u\n",
				 hw->rejected_tg, hw->rejected_dma, hw->rejected_mode,
				 hw->rejected_vf, hw->rejected_state, hw->prepared);
	written += sysfs_emit_at(buf, n + written, "isp_irqs=%u sof=%u done=%u dma_errors=%u cleared=%x\n",
				 hw->raw_irqs, hw->sof_count, hw->frame_done, hw->raw_faults, hw->dma_clear);
	return written + sysfs_emit_at(buf, n + written, "isp_run=%u reset_mask=%x resets=%u closed=%x cg=%x votes=%u changes=%u maps=%u\n",
				       hw->access, hw->reset_mask, hw->resets, hw->closed, hw->cg,
				       hw->votes, hw->calls, hw->maps);
}
#endif
