/* SPDX-License-Identifier: GPL-2.0-only */
/* Restrict this experimental path to the paired single back-camera
 * preview. It has exactly one contiguous, two-plane 640x480 output.
 */
#ifndef CHOPIN_CAM_VALID_H
#define CHOPIN_CAM_VALID_H
#include "chopin-cam-order.h"

#define PREVIEW_ENGINES 0x11110440110ULL
#define TRANSFER_ENGINES 0x44444004000ULL
#define PV_MAX_EXTRA 24

static const struct preview_key *preview_key_at(u32 position)
{
	BUILD_BUG_ON(ARRAY_SIZE(preview_keys) != PV_PREFIX + PV_TILE_OPS);
	if (position >= PV_COUNT)
		return NULL;
	if (position < PV_PREFIX)
		return &preview_keys[position];
	return &preview_keys[PV_PREFIX + (position - PV_PREFIX) % PV_TILE_OPS];
}

static const struct preview_key *transfer_key_at(u32 position)
{
	BUILD_BUG_ON(ARRAY_SIZE(transfer_keys) != PV_COPY_PREFIX + PV_COPY_TILE_OPS);
	if (position >= PV_COPY_COUNT)
		return NULL;
	if (position < PV_COPY_PREFIX)
		return &transfer_keys[position];
	return &transfer_keys[PV_COPY_PREFIX + (position - PV_COPY_PREFIX) % PV_COPY_TILE_OPS];
}

static const struct preview_key *preview_job_key(u32 position, u32 count)
{
	u32 extra;

	if (count == PV_COPY_COUNT)
		return transfer_key_at(position);
	if (count < PV_COUNT || count > PV_COUNT + PV_MAX_EXTRA)
		return NULL;
	extra = count - PV_COUNT;
	/* Following requests can repeat the COLOR0 control step before tile 0. */
	if (position >= PV_PREFIX && position < PV_PREFIX + extra)
		return preview_key_at(44);
	if (position >= PV_PREFIX + extra)
		position -= extra;
	return preview_key_at(position);
}

static bool preview_match(const struct preview_key *k, const struct mdp_op *op)
{
	if (!k || k->offset != op->offset)
		return false;
	if (k->action == PV_WAIT || k->action == PV_CLEAR) {
		if (op->op != (k->action == PV_WAIT ? 3 : 5))
			return false;
		return k->offset == 14 || k->offset == 33 || k->offset == 43 ||
		       k->offset == 2 || k->offset == 16 || k->offset == 21 || k->offset == 35;
	}
	if (op->op || op->engine != k->unit || k->offset >= 0x1000 || (k->offset & 3))
		return false;
	if (k->action == PV_BIT)
		return op->mask == 1 && op->value <= 1;
	if (k->action == PV_FULL)
		return op->mask == U32_MAX;
	return k->action == PV_MASKED && op->mask > 1 && op->mask != U32_MAX;
}

static int preview_address(struct cam_heap *h, const struct mdp_op *op)
{
	u32 need = 0;
	bool required = false;

	if (op->op)
		return 0;
	switch (op->engine) {
	case PV_DIP0:
		required = op->offset == 4;
		need = required ? 256 : 1;
		break;
	case PV_DIP1:
		if (op->offset == 0x208) {
			required = true;
			need = 4096;
		}
		break;
	case PV_WROT0:
	case PV_WROT2:
		if (op->offset == 0xf00 || op->offset == 0xf04) {
			required = true;
			need = op->offset == 0xf00 ? 640 * 480 : 640 * 240;
		}
		if (op->offset == 0xf08 && op->value)
			return -ERANGE;
		break;
	}
	if (!need || (!op->value && !required))
		return 0;
	if (op->mask != U32_MAX || !preview_span(h, op->value, 0, need))
		return -ERANGE;
	return 0;
}

static int preview_validate(struct cam_heap *h, const struct mdp_submit *s,
			    const struct mdp_op *ops, const struct preview_bounds *b,
			    u32 *rejected)
{
	u32 i;

	*rejected = 0;
	if (!ops || s->secure || s->count < PV_COUNT || s->count > PV_COUNT + PV_MAX_EXTRA ||
	    s->flags != PREVIEW_ENGINES ||
	    s->reads || s->extension)
		return -EOPNOTSUPP;
	guard(mutex)(&h->map_lock);
	for (i = 0; i < s->count; ++i) {
		const struct mdp_op *op = &ops[i];
		const struct preview_key *k = preview_job_key(i, s->count);

		*rejected = i + 1;
		if (!preview_match(k, op))
			return -EPROTO;
		if (preview_address(h, op))
			return -ERANGE;
		if (op->op)
			continue;
		if (i >= PV_PREFIX && i < PV_PREFIX + (s->count - PV_COUNT) &&
		    (op->mask != ops[44].mask || op->value > 65535))
			return -EINVAL;
		if (op->engine == PV_MSFDL && op->value != 1)
			return -EINVAL;
		if (op->engine == PV_MUTEX0 && op->offset == 0x20 && op->value != 1)
			return -EINVAL;
		if (op->engine == PV_DIP1 && op->offset == 0 && op->value != 1)
			return -EINVAL;
		if (op->engine == PV_MMSYS && op->offset >= 0xf00 && op->value > 1)
			return -EINVAL;
		if (op->engine == PV_WROT0 && (op->offset == 0x030 || op->offset == 0x03c) &&
		    op->value != 640)
			return -EINVAL;
	}
	*rejected = s->count + 1;
	if (b->format != 12 || b->tiles != PV_TILES || b->layout != 7 || b->checked != 7 || !b->cq ||
	    b->w[0] != 266 || b->w[1] != 262 || b->w[2] != 112 ||
	    b->last != 640 || b->stride != 640 || b->c_stride != 640)
		return -ERANGE;
	*rejected = 0;
	return 0;
}

/* The two input stripes overlap at the filter boundary. Output
 * stripes have no overlap. Match a completed producer on this file
 * and reject any write back to the same attachment.
 */
static int transfer_validate(struct mdp_file *f, const struct mdp_submit *s,
			     const struct mdp_op *ops, u32 *rejected)
{
	struct mdp_discovery *m = f->m;
	struct cam_heap *h = m->r->heap;
	const struct preview_input *b = &m->input;
	const struct preview_bounds *out = &m->bounds;
	u32 i, base, target, source_index, target_index;

	*rejected = 0;
	if (!ops || s->secure || s->count != PV_COPY_COUNT || s->flags != TRANSFER_ENGINES ||
	    s->reads || s->extension)
		return -EOPNOTSUPP;
	guard(mutex)(&h->map_lock);
	for (i = 0; i < s->count; ++i) {
		const struct mdp_op *op = ops + i;

		*rejected = i + 1;
		if (!preview_match(transfer_key_at(i), op))
			return -EPROTO;
		if (preview_address(h, op))
			return -ERANGE;
		if (op->op)
			continue;
		if (op->engine == PV_MUTEX0 && op->offset == 0xe0 && op->value != 1)
			return -EINVAL;
		if (op->engine == PV_MMSYS && op->value > 1)
			return -EINVAL;
		if (op->engine == PV_WROT2 && (op->offset == 0x30 || op->offset == 0x3c) &&
		    op->value != 640)
			return -EINVAL;
		if (op->engine == PV_RDMA2 && (op->offset == 0x60 || op->offset == 0x90) &&
		    (op->mask & 0xffff) != 0xffff)
			return -EINVAL;
		if (op->engine == PV_RDMA2 && (op->offset == 0x118 || op->offset == 0x120) &&
		    op->value != (i < PV_COPY_PREFIX + PV_COPY_TILE_OPS ? 0 : 512))
			return -EINVAL;
	}
	*rejected = PV_COPY_COUNT + 1;
	base = ops[47].value;
	target = ops[72].value;
	source_index = preview_span(h, base, 0, 640 * 720);
	target_index = preview_span(h, target, 0, 640 * 720);
	if (!source_index || !target_index || source_index == target_index ||
	    ops[48].value != base + 640 * 480 || ops[49].value ||
	    ops[50].value != base + 640 * 480 || ops[51].value != base + 640 * 720 ||
	    ops[52].value || ops[73].value != target + 640 * 480 || ops[74].value)
		return -ERANGE;
	*rejected = PV_COPY_COUNT + 2;
	if (b->count != 2 || b->format != 12 || b->stride != 640 || b->c_stride != 640 ||
	    b->width[0] != 536 || b->width[1] != 128 || b->height[0] != 480 || b->height[1] != 480 ||
	    out->format != 12 || out->tiles != PV_COPY_TILES || out->checked != 3 ||
	    out->layout != 3 || out->w[0] != 524 || out->w[1] != 116 || out->last != 640)
		return -ERANGE;
	*rejected = PV_COPY_COUNT + 3;
	for (i = 0; i < ARRAY_SIZE(f->produced); ++i)
		if (f->produced[i] == base) {
			*rejected = 0;
			return 0;
		}
	return -ENOENT;
}
#endif
