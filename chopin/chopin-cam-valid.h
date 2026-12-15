/* SPDX-License-Identifier: GPL-2.0-only */
/* Restrict this experimental path to the paired single back-camera
 * preview. It has exactly one contiguous, two-plane 640x480 output.
 */
#ifndef CHOPIN_CAM_VALID_H
#define CHOPIN_CAM_VALID_H
#include "chopin-cam-order.h"

#define PREVIEW_ENGINES 0x11110440110ULL

static const struct preview_key *preview_key_at(u32 position)
{
	BUILD_BUG_ON(ARRAY_SIZE(preview_keys) != PV_PREFIX + PV_TILE_OPS);
	if (position >= PV_COUNT)
		return NULL;
	if (position < PV_PREFIX)
		return &preview_keys[position];
	return &preview_keys[PV_PREFIX + (position - PV_PREFIX) % PV_TILE_OPS];
}

static bool preview_match(const struct preview_key *k, const struct mdp_op *op)
{
	if (!k || k->offset != op->offset)
		return false;
	if (k->action == PV_WAIT || k->action == PV_CLEAR) {
		if (op->op != (k->action == PV_WAIT ? 3 : 5))
			return false;
		return k->offset == 14 || k->offset == 33 || k->offset == 43;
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
	if (!ops || s->secure || s->count != PV_COUNT || s->flags != PREVIEW_ENGINES ||
	    s->reads || s->extension)
		return -EOPNOTSUPP;
	guard(mutex)(&h->map_lock);
	for (i = 0; i < s->count; ++i) {
		const struct mdp_op *op = &ops[i];
		const struct preview_key *k = preview_key_at(i);

		*rejected = i + 1;
		if (!preview_match(k, op))
			return -EPROTO;
		if (preview_address(h, op))
			return -ERANGE;
		if (op->op)
			continue;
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
	*rejected = PV_COUNT + 1;
	if (b->format != 12 || b->tiles != PV_TILES || b->layout != 7 || b->checked != 7 || !b->cq ||
	    b->w[0] != 266 || b->w[1] != 262 || b->w[2] != 112 ||
	    b->last != 640 || b->stride != 640 || b->c_stride != 640)
		return -ERANGE;
	*rejected = 0;
	return 0;
}
#endif
