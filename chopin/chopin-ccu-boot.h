/* SPDX-License-Identifier: GPL-2.0-only */
/* Run the original CCU firmware with its own DMA allocations. During
 * the boot test all sensors stay in standby and no provider is running.
 */
#ifndef CHOPIN_CCU_BOOT_H
#define CHOPIN_CCU_BOOT_H
#define CCU_RX_RING 0x3c00
#define CCU_TX_RING 0x3d00
#define CCU_RING_BYTES (8 * 24 + 8)
#define CCU_IN_BEGIN 0x3e00
#define CCU_OUT_BEGIN 0x5200
#define CCU_IPC_BUFFER 0xce88 /* _ipc_buffer in the pinned ARC ELF, 36 bytes */
#define CCU_MAILBOX_READY 0xffff0000
#define CCU_IPC_READY 0xffff00a5

struct ccu_run_buffer {
	u32 level, tags, ctrl, ref, ref_mb, backup;
};
struct control_notice {
	wait_queue_head_t wait;
	atomic_t posted;
};
struct ccu_service {
	struct control_core *core;
	struct controller_buffer ref, ctrl;
	int irq, last;
	u32 stage, booted, stopped, entered, leaves;
	u32 interrupts, messages, warnings, failures, invalid;
	u32 ack, state, mailbox, ipc;
	u32 layout;
	struct control_notice notice[6];
	bool live, complete, irq_enabled;
};

static void controller_notify(struct control_notice *n, int value)
{
	atomic_set(&n->posted, value + 4);
	wake_up_interruptible_all(&n->wait);
}

static irqreturn_t controller_irq(int irq, void *data)
{
	struct ccu_service *svc = data;
	struct control_core *p = svc->core;
	void __iomem *ring = p->data + CCU_RX_RING;
	u32 front, rear;
	int n;

	writel(0xff, p->regs + 0x54);
	readl(p->regs + 0x58);
	svc->interrupts++;
	if (!READ_ONCE(svc->live))
		return IRQ_HANDLED;
	front = readl(ring);
	for (n = 0; n < 8; n++) {
		u32 kind, index;
		void __iomem *slot;

		rear = readl(ring + 4);
		if (front >= 8 || rear >= 8) {
			svc->invalid++;
			break;
		}
		if (front == rear)
			break;
		front = (front + 1) & 7;
		slot = ring + 8 + front * 24;
		kind = readl(slot + 4);
		if (kind == 0) {
			index = readl(slot + 8);
			if (index <= 1)
				controller_notify(svc->notice, index);
		} else if (kind == 1) {
			svc->failures++;
			controller_notify(svc->notice, -1);
		} else if (kind == 2) {
			svc->warnings++;
			controller_notify(svc->notice, -2);
		} else if (kind == 3) {
			index = readl(slot + 20);
			if (index < 5) {
				controller_notify(&svc->notice[index + 1], index);
			} else if (index == 5) {
				for (index = 1; index < ARRAY_SIZE(svc->notice); index++)
					controller_notify(svc->notice + index, 5);
			}
		}
		svc->messages++;
		writel(front, ring);
	}
	return IRQ_HANDLED;
}

static int controller_stop_run(struct ccu_service *s)
{
	struct control_core *p = s->core;
	u32 val;
	int rc = 0;

	if (!s->irq_enabled)
		return 0;
	if (s->entered != s->leaves) {
		/* Original CCU system task MSG_TO_CCU_SHUTDOWN is 3. */
		writel(3, p->regs + CCU_INFO(9));
		writel(readl(p->regs + 0x3c) | BIT(0), p->regs + 0x3c);
		rc = readl_poll_timeout(p->regs + 0x28, val,
					val & (BIT(8) | BIT(12)), 80, 20000);
		s->state = val;
		if (!rc)
			s->stopped++;
		s->leaves++;
	}
	disable_irq(s->irq);
	WRITE_ONCE(s->live, false);
	s->irq_enabled = false;
	controller_write_reset(p, CCU_LOCAL_HOLD);
	if (!(p->reset & CCU_LOCAL_HOLD)) {
		p->c->r->cam->fault = true;
		return -EIO;
	}
	p->loaded = false;
	return rc;
}

/* Validate all controller-provided offsets before using any shared RAM.
 * The fixed mailbox slots and IPC areas are from the pinned ELF.
 */
static int controller_handshake(struct ccu_service *s, const struct ccu_run_buffer *args)
{
	struct control_core *p = s->core;
	void __iomem *base = p->regs;
	void __iomem *ram = p->data;
	u32 off, val, first, second;
	int i, rc;

	if (!p->checked || !p->loaded || !p->code.buf || !controller_powered(p) ||
	    s->irq_enabled || s->live)
		return -EHOSTDOWN;
	if (!(readl(base + 0x28) & CCU_HALTED) || !(readl(base + 0x0c) & BIT(6)))
		return -EBUSY;
	s->stage = 50;
	s->ack = s->mailbox = s->ipc = s->layout = 0;
	for (i = 0; i < ARRAY_SIZE(s->notice); i++)
		atomic_set(&s->notice[i].posted, 0);
	s->failures = s->invalid = 0;
	off = lower_32_bits(p->code.mapping.start) - CCU_CACHE_WINDOW;
	writel(off, base + 0x20);
	writel(args->ctrl, base + CCU_INFO(2));
	writel(args->ctrl + SZ_1M, base + CCU_INFO(3));
	writel(args->level, base + CCU_INFO(4));
	writel(args->tags, base + CCU_INFO(5));
	writel((args->ref - off) | args->ref_mb, base + CCU_INFO(6));
	writel(args->ctrl, base + CCU_INFO(21));
	writel(args->backup, ram + 20);
	writel(readl(base + 0x2c) | 0x33, base + 0x2c);
	if (readl(base + 0x20) != off || (readl(base + 0x2c) & 0x33) != 0x33 ||
	    readl(base + CCU_INFO(2)) != args->ctrl ||
	    readl(base + CCU_INFO(3)) != args->ctrl + SZ_1M ||
	    readl(base + CCU_INFO(21)) != args->ctrl)
		return -EIO;
	s->stage++;
	enable_irq(s->irq);
	s->irq_enabled = true;
	s->entered++;
	writel(readl(base + 0x24) | CCU_RUN_HANDSHAKE, base + 0x24);
	rc = readl_poll_timeout(base + 0x28, val, val & CCU_RUN_HANDSHAKE, 5, 100000);
	writel(readl(base + 0x24) & ~CCU_RUN_HANDSHAKE, base + 0x24);
	if (rc)
		return rc;
	s->ack = 1;
	s->stage++;
	rc = readl_poll_timeout(base + CCU_INFO(8), val, val == CCU_MAILBOX_READY, 60, 2000000);
	if (rc)
		return rc;
	s->ack = 2;
	s->stage++;
	first = readl(base + CCU_INFO(0));
	second = readl(base + CCU_INFO(1));
	if (first != CCU_RX_RING || second != CCU_TX_RING)
		return -EPROTO;
	for (i = 0; i < CCU_RING_BYTES; i += 4) {
		writel(0, ram + first + i);
		writel(0, ram + second + i);
	}
	wmb();
	s->mailbox = 1;
	WRITE_ONCE(s->live, true);
	s->stage++;
	writel(0, base + CCU_INFO(8));
	rc = readl_poll_timeout(base + CCU_INFO(8), val, val == CCU_IPC_READY, 60, 2000000);
	if (rc)
		return rc;
	s->ack = 3;
	s->stage++;
	s->layout = (readl(ram) == 0x80000000U + CCU_IN_BEGIN) |
		    ((readl(ram + 4) == 0x80000000U + CCU_OUT_BEGIN) << 1) |
		    ((readl(ram + 8) == CCU_IN_BEGIN) << 2) |
		    ((readl(ram + 12) == CCU_OUT_BEGIN) << 3) |
		    ((readl(ram + 16) == CCU_IPC_BUFFER) << 4);
	if (s->layout != 31)
		return -EPROTO;
	s->ipc = 1;
	s->booted++;
	s->stage = 60;
	return 0;
}

static int controller_boot_trial(struct receiver *r)
{
	struct cam_control *c = r->ccu;
	struct control_core *p;
	struct ccu_service *s;
	struct ccu_run_buffer a = {};
	int rc;

	if (!c || !c->core || !c->core->checked || r->cam->fault || r->held ||
	    r->armed || READ_ONCE(r->heap->map_count) ||
	    (!r->heap->online && atomic_read(&r->heap->clients)))
		return -EBUSY;
	p = c->core;
	s = p->service;
	if (!s || s->complete || s->live || p->awake)
		return -EBUSY;
	s->stage = 1;
	rc = raw_session_start(r->raw, false);
	if (rc)
		return rc;
	rc = ccu_attach(c, false);
	if (rc)
		goto shutdown;
	s->stage++;
	rc = controller_alloc_buf(c, &s->ref, 1, SZ_8M);
	if (rc)
		goto shutdown;
	s->stage++;
	rc = controller_alloc_buf(c, &s->ctrl, 1, SZ_4M);
	if (rc)
		goto shutdown;
	s->stage++;
	rc = controller_alloc_buf(c, &p->code, 0, SZ_8M);
	if (rc)
		goto shutdown;
	a.ctrl = lower_32_bits(s->ctrl.mapping.start);
	a.backup = a.ctrl + SZ_2M;
	a.ref = ALIGN(lower_32_bits(s->ref.mapping.start), SZ_4M);
	a.ref_mb = 4;
	if (!camera_range_ok(CCU_CTRL_START, s->ref.mapping.start, SZ_8M) ||
	    !camera_range_ok(CCU_CTRL_START, s->ctrl.mapping.start, SZ_4M) ||
	    a.ref - lower_32_bits(s->ref.mapping.start) > SZ_4M) {
		rc = -ERANGE;
		goto shutdown;
	}
	s->stage++;
	rc = controller_load_external(p);
	if (!rc)
		rc = controller_clock(p);
	if (rc)
		goto shutdown;
	writel(a.ctrl, p->regs + CCU_INFO(2));
	writel(a.ctrl + SZ_1M, p->regs + CCU_INFO(3));
	s->stage++;
	rc = controller_load_internal(p);
	if (!rc)
		rc = controller_handshake(s, &a);
	if (!rc)
		usleep_range(3000, 4000);
shutdown:
	if (s->irq_enabled) {
		int stop = controller_stop_run(s);

		if (!rc)
			rc = stop;
	}
	if (!r->cam->fault)
		rc = controller_power_off(p) ?: rc;
	if (!r->cam->fault) {
		controller_drop_buf(&p->code);
		controller_drop_buf(&s->ctrl);
		controller_drop_buf(&s->ref);
		rc = ccu_detach(c) ?: rc;
	}
	if (!r->cam->fault)
		rc = raw_session_stop(r->raw) ?: rc;
	if (!rc && (s->failures || s->invalid || !s->booted || !s->stopped))
		rc = -EIO;
	s->last = rc;
	s->complete = !rc;
	return rc;
}

static int controller_irq_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct ccu_service *s;
	int i;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->core = r->ccu->core;
	s->core->service = s;
	for (i = 0; i < ARRAY_SIZE(s->notice); ++i)
		init_waitqueue_head(&s->notice[i].wait);
	s->irq = platform_get_irq(to_platform_device(dev), K10A_ISP_LINES);
	if (s->irq < 0)
		return s->irq;
	return devm_request_irq(dev, s->irq, controller_irq, IRQF_NO_AUTOEN |
				IRQF_NO_THREAD | IRQF_TRIGGER_HIGH, "chopin-ccu", s);
}

static int controller_boot_stats(struct receiver *r, char *buf, int n)
{
	struct ccu_service *s;

	if (!r->ccu || !r->ccu->core || !r->ccu->core->service)
		return 0;
	s = r->ccu->core->service;
	return sysfs_emit_at(buf, n, "ccu_boot=%u stage=%u last=%d ack=%u mailbox=%u ipc=%u entered=%u starts=%u stops=%u returned=%u state=%x irqs=%u messages=%u warnings=%u errors=%u invalid=%u live=%u irq_on=%u layout=%u\n",
			     s->complete, s->stage, s->last, s->ack, s->mailbox, s->ipc,
			     s->entered, s->booted, s->stopped, s->leaves, s->state, s->interrupts,
			     s->messages, s->warnings, s->failures, s->invalid, s->live, s->irq_enabled, s->layout);
}
#endif
