/* SPDX-License-Identifier: GPL-2.0-only */
/* K10A's ARC camera controller has private instruction and data SRAM.
 * Use only the verified image, program in 32-bit words while halted,
 * and keep both CCU translation contexts attached until reset.
 */
#ifndef CHOPIN_CCU_LOADER_H
#define CHOPIN_CCU_LOADER_H
#include <linux/iosys-map.h>

#define CCU_GATE BIT(13)
#define CCU_LOCAL_HOLD BIT(16)
#define CCU_HALTED BIT(8)
#define CCU_IDLE_RESET 0xff3ffcffU
#define CCU_CACHE_WINDOW 0x10000000U
#define CCU_RUN_HANDSHAKE BIT(4)
#define CCU_INFO(n) (0x80 + 4 * (n))

struct controller_buffer {
	struct dma_buf *buf;
	struct camera_mapping mapping;
};
struct control_core {
	struct cam_control *c;
	struct ccu_service *service;
	void __iomem *regs, *program, *data;
	struct controller_buffer code;
	u32 stage, gates, reset, before, after, ready, word_count, payload;
	u32 ctl, mux, restored;
	bool awake, loaded, checked;
	int last;
};

static bool controller_powered(struct control_core *p)
{
	struct cam_control *c = p->c;
	struct receiver *r = c->r;
	u32 mux;

	return p->awake && c->refs == 3 && !r->cam->fault &&
	       !raw_display_check(r->raw, true) && !(readl(r->cg) & CCU_GATE) &&
	       !regmap_read(r->cam->top, 0x30, &mux) && (mux >> 24 & 0x8f) == 8;
}

static void controller_drop_buf(struct controller_buffer *d)
{
	if (d->buf) {
		mdp_unmap_buf(&d->mapping);
		dma_buf_put(d->buf);
		d->buf = NULL;
	}
}

static int controller_alloc_buf(struct cam_control *c, struct controller_buffer *d,
				unsigned int i, size_t length)
{
	struct dma_heap *heap;
	struct dma_buf *buf;
	int rc;

	if (i > 1 || !c->verified || c->refs != 3 || d->buf ||
	    !length || length > SZ_32M || !IS_ALIGNED(length, PAGE_SIZE))
		return -EINVAL;
	heap = dma_heap_find(i && length == SZ_8M ? "system" : "system-uncached");
	if (!heap)
		return -ENODEV;
	buf = dma_heap_buffer_alloc(heap, length, O_CLOEXEC | O_RDWR, 0);
	dma_heap_put(heap);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	rc = camera_map_for(c->r->mdp, &c->client[i]->dev, buf, &d->mapping, ccu_dma_base(i));
	if (rc) {
		dma_buf_put(buf);
		return rc;
	}
	d->buf = buf;
	c->maps++;
	return 0;
}

static int controller_load_external(struct control_core *p)
{
	struct dma_buf *buf = p->code.buf;
	struct iosys_map map = {};
	struct cam_control *c = p->c;
	int i, rc;

	if (!c->fw || !buf || c->refs != 3 || buf->size < SZ_4M)
		return -EINVAL;
	rc = dma_buf_begin_cpu_access(buf, DMA_BIDIRECTIONAL);
	if (rc)
		return rc;
	rc = dma_buf_vmap_unlocked(buf, &map);
	if (!rc) {
		if (map.is_iomem || !map.vaddr) {
			rc = -EIO;
		} else {
			p->payload = 0;
			for (i = 1; i <= 2; i++) {
				const struct ccu_segment *s = ccu_sections + i;
				u32 off = s->address - CCU_CACHE_WINDOW;
				const void *from = c->fw->data + s->offset;

				if (off > buf->size || s->memory > buf->size - off) {
					rc = -ERANGE;
					break;
				}
				memcpy(map.vaddr + off, from, s->bytes);
				memset(map.vaddr + off + s->bytes, 0, s->memory - s->bytes);
				if (memcmp(map.vaddr + off, from, s->bytes)) {
					rc = -EIO;
					break;
				}
				p->payload += s->bytes;
			}
		}
		dma_buf_vunmap_unlocked(buf, &map);
	}
	return dma_buf_end_cpu_access(buf, DMA_BIDIRECTIONAL) ?: rc;
}

static void controller_write_reset(struct control_core *p, u32 bits)
{
	writel(bits, p->regs);
	p->reset = readl(p->regs);
}

static int controller_clock(struct control_core *p)
{
	struct receiver *r = p->c->r;
	u32 mux;
	int rc;

	p->stage = 10;
	if (p->awake || p->c->refs != 3 || !p->c->verified || !p->c->fw ||
	    raw_display_check(r->raw, true) ||
	    regmap_read(r->cam->top, 0x30, &mux) || (mux >> 24 & 0x8f) != 8)
		return -EHOSTDOWN;
	p->mux = mux >> 24 & 0x8f;
	p->gates = readl(r->cg);
	if (!(p->gates & CCU_GATE))
		return -EBUSY;
	p->stage++;
	rc = raw_clk(r->cg, CCU_GATE, true);
	if (rc) {
		if (raw_clk(r->cg, CCU_GATE, false))
			r->cam->fault = true;
		return rc;
	}
	p->awake = true;
	p->stage++;
	p->before = readl(p->regs + 0x28);
	controller_write_reset(p, CCU_IDLE_RESET);
	controller_write_reset(p, CCU_LOCAL_HOLD);
	if (!(p->reset & CCU_LOCAL_HOLD))
		return -EIO;
	p->ctl = readl(p->regs + 0x0c);
	writel(p->ctl | BIT(6), p->regs + 0x0c);
	p->ctl = readl(p->regs + 0x0c);
	return p->ctl & BIT(6) ? 0 : -EIO;
}

static int controller_load_internal(struct control_core *p)
{
	int rc, i;
	u32 val;

	if (!controller_powered(p) || !p->c->fw)
		return -EHOSTDOWN;
	p->loaded = false;
	p->stage = 20;
	controller_write_reset(p, CCU_IDLE_RESET);
	controller_write_reset(p, CCU_LOCAL_HOLD);
	controller_write_reset(p, 0);
	udelay(10);
	controller_write_reset(p, CCU_LOCAL_HOLD);
	udelay(10);
	controller_write_reset(p, 0);
	udelay(10);
	rc = readl_poll_timeout(p->regs + 0x28, val, val & CCU_HALTED, 100, 6000);
	p->ready = val;
	if (rc)
		return rc;
	p->stage++;
	p->word_count = 0;
	for (i = 0; i < 2; i++) {
		const struct ccu_segment *s = ccu_sections + (i ? 3 : 0);
		const u8 *from = p->c->fw->data + s->offset;
		void __iomem *to = i ? p->data : p->program;
		u32 j;

		if (s->memory > SZ_128K || !IS_ALIGNED(s->memory | s->bytes, 4))
			return -EINVAL;
		p->stage = 21 + i * 2;
		for (j = 0; j < s->memory; j += 4)
			writel(j < s->bytes ? get_unaligned_le32(from + j) : 0, to + j);
		p->stage++;
		for (j = 0; j < s->memory; j += 4) {
			val = j < s->bytes ? get_unaligned_le32(from + j) : 0;
			if (readl(to + j) != val)
				return -EIO;
			p->word_count++;
		}
	}
	p->after = readl(p->regs + 0x28);
	if (!(p->after & CCU_HALTED))
		return -EIO;
	p->ctl = readl(p->regs + 0x0c);
	if (!(p->ctl & BIT(6))) {
		writel(p->ctl | BIT(6), p->regs + 0x0c);
		p->ctl = readl(p->regs + 0x0c);
		if (!(p->ctl & BIT(6)))
			return -EIO;
	}
	p->loaded = true;
	return 0;
}

static int controller_power_off(struct control_core *p)
{
	struct receiver *r = p->c->r;
	int rc;

	if (!p->awake)
		return 0;
	if (!controller_powered(p))
		goto fault;
	controller_write_reset(p, CCU_IDLE_RESET);
	controller_write_reset(p, CCU_LOCAL_HOLD);
	if (!(p->reset & CCU_LOCAL_HOLD))
		goto fault;
	udelay(100);
	rc = raw_clk(r->cg, CCU_GATE, false);
	if (rc || !(readl(r->cg) & CCU_GATE))
		goto fault;
	p->awake = false;
	p->loaded = false;
	p->restored++;
	return 0;
fault:
	r->cam->fault = true;
	return -EIO;
}

static int controller_load_trial(struct receiver *r)
{
	struct cam_control *c = r->ccu;
	struct control_core *p;
	int rc;

	if (!c || !c->verified || !c->fw || !c->core || c->core->checked ||
	    r->armed || r->held || r->cam->fault || READ_ONCE(r->heap->map_count) ||
	    (!r->heap->online && atomic_read(&r->heap->clients)))
		return -EBUSY;
	p = c->core;
	rc = raw_session_start(r->raw, false);
	if (rc)
		return rc;
	rc = ccu_attach(c, false);
	p->stage = 1;
	if (!rc)
		rc = controller_alloc_buf(c, &p->code, 0, SZ_8M);
	if (!rc) {
		p->stage++;
		rc = controller_load_external(p);
	}
	if (!rc)
		rc = controller_clock(p);
	if (!rc)
		rc = controller_load_internal(p);
	if (!r->cam->fault)
		rc = controller_power_off(p) ?: rc;
	if (!r->cam->fault) {
		controller_drop_buf(&p->code);
		rc = ccu_detach(c) ?: rc;
	}
	if (!r->cam->fault)
		rc = raw_session_stop(r->raw) ?: rc;
	p->last = rc;
	p->checked = !rc;
	if (!rc)
		p->stage = 0;
	return rc;
}

static int controller_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct control_core *p;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->c = r->ccu;
	p->c->core = p;
	p->regs = devm_ioremap(dev, 0x1a101000, SZ_4K);
	p->program = devm_ioremap(dev, 0x1a140000, SZ_128K);
	p->data = devm_ioremap(dev, 0x1a120000, SZ_128K);
	return p->regs && p->program && p->data ? 0 : -ENOMEM;
}

static int controller_stats(struct receiver *r, char *buf, int n)
{
	struct control_core *p;

	if (!r->ccu || !r->ccu->core)
		return 0;
	p = r->ccu->core;
	return sysfs_emit_at(buf, n, "ccu_load=%u stage=%u last=%d awake=%u loaded=%u gated=%u mux=%x rst=%x ctl=%x before=%x ready=%x after=%x words=%u external=%u\n",
			     p->checked, p->stage, p->last, p->awake, p->loaded, p->restored,
			     p->mux, p->reset, p->ctl, p->before, p->ready, p->after,
			     p->word_count, p->payload);
}
#endif
