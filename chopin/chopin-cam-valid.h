/* SPDX-License-Identifier: GPL-2.0-only */
/* Generalized safe MT6893 MDP/DIP validator. Enforce strict engine and
 * register whitelists, hardware event filtering (never touch display),
 * and active non-firmware DMA-BUF bounds on every DMA address register.
 */
#ifndef CHOPIN_CAM_VALID_H
#define CHOPIN_CAM_VALID_H

#define MDP_ALLOWED_FLAGS	(GENMASK_ULL(43, 4) | BIT_ULL(49) | GENMASK_ULL(61, 51))

struct mdp_rdma_state {
	u32 base[3];
	u32 idx[3];
};

struct mdp_wrot_state {
	u32 base[3];
	u32 idx[3];
	u32 off[3];
	u32 stride[3];
	u32 target, ctrl, main_buf;
};

static int dip_cq_thread(u16 offset)
{
	if (offset == 0x208)
		return 0;
	if (offset >= 0x220 && offset <= 0x2ec && !((offset - 0x220) % 12))
		return 1 + (offset - 0x220) / 12;
	return -1;
}

/* Compressed MTK video carries two length tables in the source
 * DMA-BUF. These are addresses, not ordinary configuration words.
 */
static bool mdp_rdma_ufo_base(u16 off)
{
	return off == 0xf20 || off == 0xf28;
}

static bool mdp_is_dma_addr_reg(u16 engine, u16 offset)
{
	if (engine >= 1 && engine <= 4)
		return offset == 0x040 || offset == 0x048 || offset == 0x050 ||
		       offset == 0x100 || offset == 0x108 || offset == 0x110 ||
		       offset == 0xf00 || offset == 0xf08 || offset == 0xf10 ||
		       mdp_rdma_ufo_base(offset) ||
		       (offset >= 0xf30 && offset <= 0xf3c);
	if (engine >= 17 && engine <= 20)
		return offset == 0x028 || offset == 0xf00 || offset == 0xf04 ||
		       offset == 0xf08 || (offset >= 0xf34 && offset <= 0xf3c);
	if (engine == 32)
		return offset == 0x7c0 || offset == 0x804 ||
		       (offset >= 0x900 && offset <= 0xcc0 && !(offset & 0x3f));
	if (engine == 33)
		return offset == 0x500 || offset == 0x804 ||
		       (offset >= 0x900 && offset <= 0xcc0 && !(offset & 0x3f));
	if (engine == 35 || engine == 39)
		return true;
	if (engine == 36 || engine == 40)
		return dip_cq_thread(offset) >= 0;
	if (engine == 37 || engine == 41)
		return offset == 0xae8 || offset == 0xbe8;
	return false;
}

static bool mdp_write_reg_allowed(u16 engine, u16 offset)
{
	if (engine >= MDP_UNIT_COUNT || offset >= 0x1000 || (offset & 3))
		return false;
	switch (engine) {
	case 0: /* MMSYS_CONFIG: routing & direct-link relay only, never CG/reset */
		return (offset >= 0x920 && offset <= 0x92c) ||
		       (offset >= 0xf10 && offset <= 0xf7c);
	case 31: /* MMSYS_MUTEX: mutex 0..7 EN/CTL/MOD0/MOD1 */
		return offset >= 0x20 && offset < 0x120 &&
		       ((offset & 0x1f) == 0x00 || (offset & 0x1f) == 0x0c ||
			(offset & 0x1f) == 0x10 || (offset & 0x1f) == 0x14);
	case 34: /* IMG1_CONFIG: never CG/reset (< 0x40) */
	case 38: /* IMG2_CONFIG */
		return (offset >= 0x40 && offset < 0x100) ||
		       (offset >= 0x200 && offset < 0x300);
	case 35: /* DIP_A0 / DIP_B0: TDRI base + DMA base registers */
	case 39:
		return offset == 0x004 || (offset >= 0x200 && !(offset & 0xf));
	default:
		return true;
	}
}

static int mdp_check_wrot_trigger(struct cam_heap *h, const struct mdp_wrot_state *w)
{
	u32 width = w->target & 0x1fff;
	u32 height = (w->target >> 16) & 0x1fff;
	/* MT6893 VIDO_CTRL places rotation in bits [30:29] and flip in [28] (mask 0xf131510f). */
	bool rotated = !!(w->ctrl & (GENMASK(31, 28) | GENMASK(26, 24)));
	int p;

	if (!w->idx[0]) {
		pr_warn_ratelimited("chopin-wrot: no idx0 ctrl=%#x target=%#x base=%#x off=%#x\n",
				    w->ctrl, w->target, w->base[0], w->off[0]);
		return -ERANGE;
	}
	if (preview_span(h, w->base[0], w->off[0], 1) != w->idx[0]) {
		pr_warn_ratelimited("chopin-wrot: span0 ctrl=%#x target=%#x base=%#x off=%#x stride=%u\n",
				    w->ctrl, w->target, w->base[0], w->off[0], w->stride[0]);
		return -ERANGE;
	}
	for (p = 1; p < 3; p++) {
		if (!w->base[p])
			continue;
		if (!w->idx[p] || preview_span(h, w->base[p], w->off[p], 1) != w->idx[p]) {
			pr_warn_ratelimited("chopin-wrot: span%d ctrl=%#x target=%#x base=%#x off=%#x stride=%u\n",
					    p, w->ctrl, w->target, w->base[p], w->off[p], w->stride[p]);
			return -ERANGE;
		}
	}
	if (!rotated && width && height && w->stride[0] && (w->ctrl & 31) == 12) {
		u64 y_need = (u64)(height - 1) * w->stride[0] + width;

		if (y_need > U32_MAX ||
		    preview_span(h, w->base[0], w->off[0], (u32)y_need) != w->idx[0]) {
			pr_warn_ratelimited("chopin-wrot: yneed ctrl=%#x w=%u h=%u stride=%u off=%#x need=%llu\n",
					    w->ctrl, width, height, w->stride[0], w->off[0], y_need);
			return -ERANGE;
		}
		if (w->base[1] && w->stride[1] && height >= 2) {
			u64 c_need = (u64)(height / 2 - 1) * w->stride[1] + width;

			if (c_need > U32_MAX ||
			    preview_span(h, w->base[1], w->off[1], (u32)c_need) != w->idx[1]) {
				pr_warn_ratelimited("chopin-wrot: cneed ctrl=%#x w=%u h=%u stride=%u off=%#x need=%llu\n",
						    w->ctrl, width, height, w->stride[1], w->off[1], c_need);
				return -ERANGE;
			}
		}
	}
	return 0;
}

static int mdp_validate_write(struct cam_heap *h, const struct mdp_op *op,
			      struct mdp_rdma_state rdma[4],
			      struct mdp_wrot_state wrot[4],
			      u32 dip_cq_ok[2], u32 *mfb_cq_ok)
{
	u16 eng = op->engine, off = op->offset;
	u32 val = op->value, mask = op->mask;

	if (!mask || !mdp_write_reg_allowed(eng, off))
		return -EPROTO;
	if (eng == 31 && (off & 0x1f) == 0 && (val & mask) > 1)
		return -EINVAL;

	/* MDP_RDMA0..3 */
	if (eng >= 1 && eng <= 4) {
		struct mdp_rdma_state *s = &rdma[eng - 1];

		if (mdp_rdma_ufo_base(off)) {
			/* WRITE_FD has already resolved the per-job mapping.
			 * Reject partial or out-of-buffer addresses, including
			 * a length word straddling the end of a DMA-BUF.
			 */
			if (mask != U32_MAX ||
			    (val && !preview_span(h, val, 0, sizeof(u32))))
				return -ERANGE;
		} else if (off == 0xf00 || off == 0xf08 || off == 0xf10 ||
		    off == 0x040 || off == 0x048 || off == 0x050) {
			u32 p = (off >= 0xf00) ? ((off - 0xf00) >> 3) : ((off - 0x040) >> 3);

			if (mask != U32_MAX)
				return -ERANGE;
			s->base[p] = val;
			s->idx[p] = val ? preview_span(h, val, 0, 1) : 0;
			if (val && !s->idx[p])
				return -ERANGE;
		} else if (off == 0x100 || off == 0x108 || off == 0x110) {
			u32 p = (off - 0x100) >> 3;

			if (mask != U32_MAX)
				return -ERANGE;
			if (val) {
				u32 len;

				if (!s->idx[p] || val < s->base[p])
					return -ERANGE;
				len = val > s->base[p] ? val - s->base[p] : 1;
				if (preview_span(h, s->base[p], 0, len) != s->idx[p])
					return -ERANGE;
			}
		} else if (off >= 0xf30 && off <= 0xf3c) {
			if (val & mask)
				return -ERANGE;
		} else if (off == 0x000 && (val & mask & 1)) {
			if (!s->idx[0])
				return -ERANGE;
		}
		return 0;
	}

	/* MDP_WROT0..3 */
	if (eng >= 17 && eng <= 20) {
		struct mdp_wrot_state *w = &wrot[eng - 17];

		if (off == 0xf00 || off == 0xf04 || off == 0xf08 || off == 0x028) {
			u32 p = off == 0x028 ? 0 : ((off - 0xf00) >> 2);

			if (mask != U32_MAX)
				return -ERANGE;
			w->base[p] = val;
			w->idx[p] = val ? preview_span(h, val, 0, 1) : 0;
			if (val && !w->idx[p])
				return -ERANGE;
		} else if (off >= 0xf34 && off <= 0xf3c) {
			if (val & mask)
				return -ERANGE;
		} else if (off == 0x000) {
			w->ctrl = (w->ctrl & ~mask) | (val & mask);
		} else if (off == 0x008) {
			w->main_buf = (w->main_buf & ~mask) | (val & mask);
		} else if (off == 0x024) {
			w->target = (w->target & ~mask) | (val & mask);
		} else if (off == 0x02c) {
			w->off[0] = (w->off[0] & ~mask) | (val & mask);
		} else if (off == 0x030) {
			w->stride[0] = ((w->stride[0] & ~mask) | (val & mask)) & 0xffff;
		} else if (off == 0x038) {
			w->off[1] = (w->off[1] & ~mask) | (val & mask);
		} else if (off == 0x03c) {
			w->stride[1] = ((w->stride[1] & ~mask) | (val & mask)) & 0xffff;
		} else if (off == 0x068) {
			w->off[2] = (w->off[2] & ~mask) | (val & mask);
		} else if (off == 0x06c) {
			w->stride[2] = ((w->stride[2] & ~mask) | (val & mask)) & 0xffff;
		} else if (off == 0x07c && (val & mask & 1)) {
			return mdp_check_wrot_trigger(h, w);
		}
		return 0;
	}

	/* MSFDL (eng 32) / MSSDL (eng 33) CQ, TDRI, DMA base addresses and triggers */
	if (eng == 32 || eng == 33) {
		u32 cq_off = eng == 32 ? 0x7c0 : 0x500;
		u32 start_off = eng == 32 ? 0x7cc : 0x50c;
		u32 bit = BIT(eng - 32);

		if (mdp_is_dma_addr_reg(eng, off)) {
			u32 addr = val & mask;
			u32 need = (off == cq_off || off == 0x804) ? 32 : 16;

			if ((mask & 0xfffffff0U) != 0xfffffff0U)
				return -ERANGE;
			if (addr) {
				if (!preview_span(h, addr, 0, need))
					return -ERANGE;
				if (off == cq_off)
					*mfb_cq_ok |= bit;
			} else if (off == cq_off) {
				*mfb_cq_ok &= ~bit;
			}
			return 0;
		}
		if (off == start_off && (val & mask & 1)) {
			if (!(*mfb_cq_ok & bit))
				return -ERANGE;
		}
		return 0;
	}

	/* DIP_A0 / DIP_B0 DMA base addresses */
	if (eng == 35 || eng == 39) {
		u32 need = off == 0x004 ? 256 : 1;

		if (mask != U32_MAX)
			return -ERANGE;
		if (!val && off == 0x004)
			return -ERANGE;
		if (val && !preview_span(h, val, 0, need))
			return -ERANGE;
		return 0;
	}

	/* DIP_A1 / DIP_B1 CQ base addresses and trigger */
	if (eng == 36 || eng == 40) {
		int d = eng == 40;
		int thr = dip_cq_thread(off);

		if (thr >= 0) {
			if (mask != U32_MAX)
				return -ERANGE;
			if (!val && thr == 0)
				return -ERANGE;
			if (val) {
				if (!preview_span(h, val, 0, 256))
					return -ERANGE;
				dip_cq_ok[d] |= BIT(thr);
			} else {
				dip_cq_ok[d] &= ~BIT(thr);
			}
		} else if (off == 0x000) {
			u32 trig = val & mask;

			if (trig & ~GENMASK(18, 0))
				return -EINVAL;
			if ((trig & dip_cq_ok[d]) != trig)
				return -ERANGE;
		}
		return 0;
	}

	/* DIP_A7 / DIP_B7 UFBC base addresses */
	if ((eng == 37 || eng == 41) && (off == 0xae8 || off == 0xbe8)) {
		if (mask != U32_MAX)
			return -ERANGE;
		if (val && !preview_span(h, val, 0, 1))
			return -ERANGE;
	}
	return 0;
}

static int mdp_validate_job(struct mdp_file *f, const struct mdp_submit *s,
			    const struct mdp_op *ops, u32 *rejected)
{
	struct cam_heap *h = f->media ? f->codec_job : f->m->r->heap;
	struct mdp_rdma_state rdma[4] = {};
	struct mdp_wrot_state wrot[4] = {};
	u32 dip_cq_ok[2] = {};
	u32 mfb_cq_ok = 0;
	u32 i;
	int rc;

	*rejected = 0;
	if (!h || !ops || s->secure || !s->count || s->count > MDP_MAX_OPS ||
	    (s->flags & ~MDP_ALLOWED_FLAGS) || s->reads || s->extension)
		return -EOPNOTSUPP;
	guard(mutex)(&h->map_lock);
	for (i = 0; i < s->count; ++i) {
		const struct mdp_op *op = &ops[i];

		*rejected = i + 1;
		switch (op->op) {
		case 0: /* WRITE */
			rc = mdp_validate_write(h, op, rdma, wrot, dip_cq_ok, &mfb_cq_ok);
			if (rc)
				return rc;
			break;
		case 1: /* READ -> private readback slot */
			if (op->engine >= MDP_UNIT_COUNT ||
			    op->offset >= 0x1000 || (op->offset & 3))
				return -EPROTO;
			if (!mdp_slot_ptr(f, op->value, NULL))
				return -EINVAL;
			break;
		case 2: /* POLL */
			if (op->engine >= MDP_UNIT_COUNT ||
			    op->offset >= 0x1000 || (op->offset & 3))
				return -EPROTO;
			break;
		case 3: /* WAIT */
		case 4: /* WAIT_NO_CLEAR */
			if (!mdp_event_allowed(op->offset))
				return -EPROTO;
			break;
		case 5: /* CLEAR */
			if (!mdp_event_allowed(op->offset) &&
			    !mdp_sync_token_allowed(op->offset))
				return -EPROTO;
			break;
		case 6: /* SET */
		case 7: /* ACQUIRE */
			if (!mdp_sync_token_allowed(op->offset))
				return -EPROTO;
			break;
		case 9: { /* WRITE_FROM_REG */
			u16 src_off = op->value & 0xffff;
			u16 src_eng = op->value >> 16;

			if (!mdp_write_reg_allowed(op->engine, op->offset) ||
			    mdp_is_dma_addr_reg(op->engine, op->offset))
				return -EPROTO;
			if (src_eng >= MDP_UNIT_COUNT ||
			    src_off >= 0x1000 || (src_off & 3))
				return -EPROTO;
			break;
		}
		case 14: /* NOP */
			break;
		default:
			return -EOPNOTSUPP;
		}
	}
	*rejected = 0;
	return 0;
}
#endif
