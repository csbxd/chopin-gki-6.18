/* SPDX-License-Identifier: GPL-2.0-only */
/* Sensor output is enabled only in the explicit chart trial. Keep
 * mode programming, pattern verification and stream-on separate.
 */
#ifndef CHOPIN_CAM_PREVIEW_H
#define CHOPIN_CAM_PREVIEW_H

#include "chopin-sensor-modes.h"

struct ov_table {
	const u32 *regs;
	u32 count;
};
#define MODE_TABLE(m) { .regs = mode_##m, .count = ARRAY_SIZE(mode_##m) }
static const struct ov_table ov_modes[2][11] = {
	{
		MODE_TABLE(ov64b40sunny_preview),
		MODE_TABLE(ov64b40sunny_preview),
		MODE_TABLE(ov64b40sunny_normal_video),
		MODE_TABLE(ov64b40sunny_hs_video),
		MODE_TABLE(ov64b40sunny_preview),
		MODE_TABLE(ov64b40sunny_preview),
		MODE_TABLE(ov64b40sunny_custom2),
		MODE_TABLE(ov64b40sunny_custom3),
		MODE_TABLE(ov64b40sunny_custom4),
		MODE_TABLE(ov64b40sunny_custom5),
		MODE_TABLE(ov64b40sunny_preview),
	}, {
		MODE_TABLE(ov16a1qofilm_preview),
		MODE_TABLE(ov16a1qofilm_capture),
		MODE_TABLE(ov16a1qofilm_capture),
		MODE_TABLE(ov16a1qofilm_hs_video),
		MODE_TABLE(ov16a1qofilm_preview),
		MODE_TABLE(ov16a1qofilm_custom1),
		MODE_TABLE(ov16a1qofilm_preview),
	}
};
#undef MODE_TABLE

static int ov_stream_bit(struct receiver *r, bool on)
{
	struct attempt *a = r->held;
	u8 bytes[] = { 0x01, 0x00, on };
	struct i2c_msg transfer;
	int rc;

	if (!a || !a->chip || r->held_slot > 1)
		return -ENODEV;
	if (on && (!r->chart || !r->mode_set || !r->isp_enabled || r->cam->fault ||
		   !r->raw || r->raw->endpoints != 15 || !r->mdp->pm_on || !sen_live(r)))
		return -EHOSTDOWN;
	if (on) {
		rc = ov_verify(a, 0x5081, 0x09);
		if (rc)
			return rc;
		usleep_range(5000, 5500);
	}
	transfer = (struct i2c_msg){ .addr = a->chip->addr, .len = 3, .buf = bytes };
	rc = i2c_transfer(a->chip->adapter, &transfer, 1);
	if (rc != 1)
		return rc < 0 ? rc : -EIO;
	r->streaming = on;
	usleep_range(5000, 5500);
	rc = ov_verify(a, 0x0100, on);
	if (!rc) {
		if (on)
			r->stream_on++;
		else
			r->stream_off++;
	}
	return rc;
}

static int ov_finish_output(struct receiver *r)
{
	int rc = 0;

	if (r->streaming)
		rc = ov_stream_bit(r, false);
	r->mode_set = false;
	r->streaming = false;
	return rc;
}

static int ov_set_mode(struct receiver *r, u32 slot, u32 mode)
{
	const struct ov_table *table;
	struct attempt *a = r->held;
	u8 expect[8] = {};
	u32 seen = 0;
	int i, rc;

	if (slot > 1 || mode >= ARRAY_SIZE(ov_modes[slot]) || !ov_modes[slot][mode].regs)
		return -EINVAL;
	if (!r->armed || !a || r->held_slot != slot || !r->chart ||
	    !r->isp_enabled || !r->domain_owned || r->cam->fault || !sen_live(r))
		return -EHOSTDOWN;
	if (r->streaming)
		return -EBUSY;
	if (r->mode_set && mode == r->scenario[slot])
		return 0;
	r->mode_set = false;
	table = &ov_modes[slot][mode];
	rc = ov_verify(a, 0x0100, 0);
	if (rc)
		return rc;
	for (i = 0; i < table->count; ++i) {
		u32 item = table->regs[i];
		u16 reg = item >> 8;

		rc = ov_setting(a, item);
		if (rc)
			return rc;
		if (reg >= 0x3808 && reg <= 0x380f) {
			expect[reg - 0x3808] = item;
			seen |= BIT(reg - 0x3808);
		}
	}
	if (seen != 255)
		return -EINVAL;
	for (i = 0; i < ARRAY_SIZE(expect); ++i) {
		rc = ov_verify(a, 0x3808 + i, expect[i]);
		if (rc)
			return rc;
	}
	rc = ov_setting(a, 0x508109);
	if (!rc)
		rc = ov_verify(a, 0x5081, 9);
	if (rc)
		return rc;
	r->scenario[slot] = mode;
	r->width = (expect[0] << 8) | expect[1];
	r->height = (expect[2] << 8) | expect[3];
	r->mode_set = true;
	r->mode_writes++;
	return 0;
}

static int ov_control(struct receiver *r, struct file *file, void __user *data)
{
	struct ov_request req;
	int rc;

	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	if (req.slot > 1 || !(r->visible & BIT(req.slot)) || !r->held ||
	    r->held_slot != req.slot || r->owner != file)
		return -EACCES;
	r->controls++;
	rc = ov_set_mode(r, req.slot, req.scenario);
	if (rc)
		r->output_error = rc;
	return rc;
}

static int ov_change_stream(struct receiver *r, struct file *file, u32 slot, bool on)
{
	int rc = 0;

	if (slot > 1 || !r->held || r->held_slot != slot || r->owner != file)
		return -EACCES;
	if (on && !r->chart)
		return -EOPNOTSUPP;
	if (on && !r->mode_set)
		rc = ov_set_mode(r, slot, r->scenario[slot]);
	if (!rc && on != r->streaming)
		rc = ov_stream_bit(r, on);
	if (rc)
		r->output_error = rc;
	return rc;
}
#endif
