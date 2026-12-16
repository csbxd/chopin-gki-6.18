/* SPDX-License-Identifier: GPL-2.0-only */
/* Sensor output is enabled only in the explicit chart trial. Keep
 * mode programming, pattern verification and stream-on separate.
 */
#ifndef CHOPIN_CAM_PREVIEW_H
#define CHOPIN_CAM_PREVIEW_H

#include "chopin-ov-modes.h"

static int ov_field(struct receiver *r, u16 reg, u8 value)
{
	return ov_setting(r->held, ((u32)reg << 8) | value);
}

/* The paired OV drivers use group 0 for frame length and a second
 * group for the shutter. OV16 reuses group 0 for that second write.
 */
static int ov_group(struct receiver *r, u32 lines, u32 shutter)
{
	bool rear = r->held_slot == 0;
	u8 group = rear && shutter ? 1 : 0;
	int rc;

	rc = ov_field(r, 0x3208, group);
	if (!rc && rear)
		rc = ov_field(r, 0x3840, lines >> 16);
	if (!rc)
		rc = ov_field(r, 0x380e, lines >> 8);
	if (!rc)
		rc = ov_field(r, 0x380f, lines);
	if (!rc && shutter)
		rc = ov_field(r, 0x3500, shutter >> 16);
	if (!rc && shutter)
		rc = ov_field(r, 0x3501, shutter >> 8);
	if (!rc && shutter)
		rc = ov_field(r, 0x3502, shutter);
	if (!rc)
		rc = ov_field(r, 0x3208, 0x10 | group);
	if (!rc)
		rc = ov_field(r, 0x3208, 0xa0 | group);
	return rc;
}

static int ov_exposure(struct receiver *r, u32 value)
{
	u32 slot = r->held_slot;
	u32 minimum = sensor_modes[slot][r->scenario[slot]].period >> 16;
	u32 lines, exposure;
	int rc;

	if (!minimum)
		return -EINVAL;
	if (slot == 2) {
		exposure = clamp_t(u32, value, 4, 0x3fff - 16);
		lines = min_t(u32, max_t(u32, exposure + 16, minimum), 0x3fff);
		rc = ov_field(r, 0xfe, 0x00);
		if (!rc)
			rc = ov_field(r, 0x41, (lines >> 8) & 0x3f);
		if (!rc)
			rc = ov_field(r, 0x42, lines & 0xff);
		if (!rc)
			rc = ov_field(r, 0x03, (exposure >> 8) & 0x3f);
		if (!rc)
			rc = ov_field(r, 0x04, exposure & 0xff);
	} else if (slot == 3) {
		exposure = clamp_t(u32, value, 20, 0xffff - 10);
		lines = min_t(u32, max_t(u32, exposure + 10, minimum), 0xffff);
		rc = ov_field(r, 0x0104, 0x01);
		if (!rc)
			rc = ov_field(r, 0x3060, 0x00);
		if (!rc)
			rc = ov_field(r, 0x0340, lines >> 8);
		if (!rc)
			rc = ov_field(r, 0x0341, lines & 0xff);
		if (!rc)
			rc = ov_field(r, 0x0202, exposure >> 8);
		if (!rc)
			rc = ov_field(r, 0x0203, exposure & 0xff);
		if (!rc)
			rc = ov_field(r, 0x0104, 0x00);
	} else if (slot == 1) {
		exposure = clamp_t(u32, value, 8, 0x7fe1);
		lines = (max_t(u32, exposure + 8, minimum) + 1) & ~1U;
		if (exposure > 0x2000)
			lines = lines - exposure + 0x2000;
		rc = ov_group(r, lines, 0);
		if (!rc)
			rc = ov_group(r, lines, exposure);
	} else {
		exposure = clamp_t(u32, value, 8, 0xffffe9 - 24) & ~1U;
		lines = max_t(u32, exposure + 24, minimum) & ~1U;
		rc = ov_group(r, lines, 0);
		if (!rc)
			rc = ov_group(r, lines, exposure);
	}
	if (!rc) {
		r->frame_lines = lines;
		r->exposures++;
	}
	return rc;
}

static int ov_gain(struct receiver *r, u32 value)
{
	u32 slot = r->held_slot;
	int rc;

	if (slot == 2) {
		static const u16 agc[16] = {
			1024, 1536, 2035, 2519, 3165, 3626, 4147, 4593,
			5095, 5697, 6270, 6714, 7210, 7686, 8214, 10337,
		};
		u32 reg_gain = clamp_t(u32, value << 4, 1024, 12 * 1024);
		u32 dgain;
		int idx;

		for (idx = ARRAY_SIZE(agc) - 1; idx > 0; idx--)
			if (reg_gain >= agc[idx])
				break;
		dgain = (reg_gain * 1024U) / agc[idx];
		rc = ov_field(r, 0xfe, 0x00);
		if (!rc)
			rc = ov_field(r, 0xb6, idx);
		if (!rc)
			rc = ov_field(r, 0xb1, (dgain >> 8) & 0x1f);
		if (!rc)
			rc = ov_field(r, 0xb2, dgain & 0xff);
	} else if (slot == 3) {
		u32 gain = clamp_t(u32, value, 64, 1024);
		u32 reg_gain = 1024U - (1024U * 64U) / gain;

		rc = ov_field(r, 0x0104, 0x01);
		if (!rc)
			rc = ov_field(r, 0x0204, (reg_gain >> 8) & 0xff);
		if (!rc)
			rc = ov_field(r, 0x0205, reg_gain & 0xff);
		if (!rc)
			rc = ov_field(r, 0x0104, 0x00);
	} else {
		u32 gain = clamp_t(u32, value, 64, slot ? 1024 : 992);
		u32 analog = min_t(u32, gain, 992) * 4;
		u32 digital = gain > 992 ? ((gain * 1024 / 992) << 6) : 0x10000;

		rc = ov_field(r, 0x3508, analog >> 8);
		if (!rc)
			rc = ov_field(r, 0x3509, analog);
		if (!rc)
			rc = ov_field(r, 0x350a, digital >> 16);
		if (!rc)
			rc = ov_field(r, 0x350b, digital >> 8);
		if (!rc)
			rc = ov_field(r, 0x350c, digital);
	}
	if (!rc)
		r->gains++;
	return rc;
}

static bool ov_stream_allowed(const struct receiver *r)
{
	return r->chart || r->live;
}

static u32 ov_pattern_word(const struct receiver *r, u32 slot)
{
	return r->chart ? ov_chart_words[slot] : ov_live_words[slot];
}

static int ov_set_control(struct receiver *r, struct file *file, const struct camera_feature *q)
{
	u32 size, value;
	int rc;

	r->last_control = q->number;
	if (!r->held || !ov_stream_allowed(r) || r->owner != file || q->slot != r->held_slot ||
	    q->slot >= ARRAY_SIZE(ov_modes) || r->cam->fault || !sen_live(r))
		return r->output_error = -EACCES;
	if (q->number == KD_SET_PDAF) {
		u16 mode;

		/* OV64B records this selector in its session state. The active
		 * scenario table already describes the associated VC layout.
		 */
		if (get_user(size, (u32 __user *)u64_to_user_ptr(q->size)) ||
		    size < sizeof(mode) || get_user(mode, (u16 __user *)u64_to_user_ptr(q->result)))
			return -EFAULT;
		if (mode && q->slot)
			return -EOPNOTSUPP;
		r->pdaf_mode = mode;
		r->pdaf_calls++;
		return 0;
	}
	if (get_user(size, (u32 __user *)u64_to_user_ptr(q->size)) || size < 4 ||
	    get_user(value, (u32 __user *)u64_to_user_ptr(q->result)))
		return r->output_error = -EFAULT;
	if (q->number == KD_SET_HDR)
		return value ? -EOPNOTSUPP : 0;
	rc = q->number == KD_EXPOSURE ? ov_exposure(r, value) : ov_gain(r, value);
	if (rc)
		r->output_error = rc;
	return rc;
}

/* Only used for public timing and test mode registers. */
static int ov_check(struct receiver *r, u32 step, u16 reg, u8 value)
{
	u8 actual = 0;
	int rc = ov_read(r->held, reg, &actual);

	if (rc || actual != value) {
		r->output_step = step;
		r->output_reg = reg;
		r->expected = value;
		r->observed = actual;
		return rc ?: -EIO;
	}
	return 0;
}

static int ov_stream_bit(struct receiver *r, bool on)
{
	struct attempt *a = r->held;
	bool gc = r->held_slot == 2;
	u8 bytes[3];
	u16 reg = gc ? 0x3e : 0x0100;
	u8 want = gc ? (on ? 0x90 : 0x00) : on;
	struct i2c_msg transfer;
	int rc;

	if (!a || !a->chip || r->held_slot >= ARRAY_SIZE(ov_modes))
		return -ENODEV;
	if (on && (!ov_stream_allowed(r) || !r->mode_set || !r->isp_enabled || r->cam->fault ||
		   !r->raw || r->raw->endpoints != 15 || !r->mdp->pm_on || !sen_live(r)))
		return -EHOSTDOWN;
	if (on) {
		u32 chart = ov_pattern_word(r, r->held_slot);

		if (gc) {
			rc = ov_field(r, 0xfe, 0x01);
			if (!rc)
				rc = ov_check(r, 6, chart >> 8, (u8)chart);
			if (!rc)
				rc = ov_field(r, 0xfe, 0x00);
		} else {
			rc = ov_check(r, 6, chart >> 8, (u8)chart);
		}
		if (rc)
			return rc;
		usleep_range(5000, 5500);
	} else if (r->streaming) {
		isp_stop_input(r);
	}
	if (gc) {
		bytes[0] = 0x3e;
		bytes[1] = want;
		transfer = (struct i2c_msg){ .addr = a->chip->addr, .len = 2, .buf = bytes };
	} else {
		bytes[0] = 0x01;
		bytes[1] = 0x00;
		bytes[2] = want;
		transfer = (struct i2c_msg){ .addr = a->chip->addr, .len = 3, .buf = bytes };
	}
	rc = i2c_transfer(a->chip->adapter, &transfer, 1);
	if (rc != 1) {
		r->output_step = 7;
		return rc < 0 ? rc : -EIO;
	}
	r->streaming = on;
	if (gc && !on)
		usleep_range(35000, 36000);
	else
		usleep_range(5000, 5500);
	rc = ov_check(r, 8, reg, want);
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
	u32 seen = 0, pat;
	int i, rc;

	if (slot >= ARRAY_SIZE(ov_modes) || mode >= ARRAY_SIZE(ov_modes[slot]) ||
	    !ov_modes[slot][mode].regs)
		return -EINVAL;
	if (!r->armed || !a || r->held_slot != slot || !ov_stream_allowed(r) ||
	    !r->isp_enabled || !r->domain_owned || r->cam->fault || !sen_live(r))
		return -EHOSTDOWN;
	if (r->streaming)
		return -EBUSY;
	if (r->mode_set && mode == r->scenario[slot])
		return 0;
	r->mode_set = false;
	pat = ov_pattern_word(r, slot);
	if (slot == 2) {
		rc = ov_field(r, 0xfe, 0x00);
		if (!rc)
			rc = ov_check(r, 1, 0x3e, 0);
		if (!rc)
			rc = ov_field(r, 0xfe, 0x01);
		if (!rc)
			rc = ov_setting(a, pat);
		if (rc) {
			r->output_step = 4;
			return rc;
		}
		usleep_range(1000, 1500);
		rc = ov_check(r, 5, pat >> 8, (u8)pat);
		if (!rc)
			rc = ov_field(r, 0xfe, 0x00);
		if (rc)
			return rc;
		r->scenario[slot] = mode;
		r->frame_lines = 1276;
		r->width = 1600;
		r->height = 1200;
		r->mode_set = true;
		r->mode_writes++;
		return 0;
	}
	table = &ov_modes[slot][mode];
	rc = ov_check(r, 1, 0x0100, 0);
	if (rc)
		return rc;
	for (i = 0; i < table->count; ++i) {
		u32 item = table->regs[i];
		u16 reg = item >> 8;

		rc = ov_setting(a, item);
		if (rc) {
			r->output_step = 2;
			r->output_reg = reg;
			return rc;
		}
		if (slot == 3) {
			if (reg == 0x034c || reg == 0x034d || reg == 0x034e || reg == 0x034f) {
				expect[reg - 0x034c] = item;
				seen |= BIT(reg - 0x034c);
			} else if (reg == 0x0340 || reg == 0x0341) {
				expect[4 + (reg - 0x0340)] = item;
				seen |= BIT(4 + (reg - 0x0340));
			}
		} else if (reg >= 0x3808 && reg <= 0x380f) {
			expect[reg - 0x3808] = item;
			seen |= BIT(reg - 0x3808);
		}
	}
	if (seen != (slot == 3 ? 0x3fU : 255U))
		return -EINVAL;
	usleep_range(5000, 5500);
	if (slot == 3) {
		static const u16 imx_check[6] = { 0x034c, 0x034d, 0x034e, 0x034f, 0x0340, 0x0341 };

		for (i = 0; i < ARRAY_SIZE(imx_check); ++i) {
			rc = ov_check(r, 3, imx_check[i], expect[i]);
			if (rc)
				return rc;
		}
	} else {
		for (i = 0; i < ARRAY_SIZE(expect); ++i) {
			rc = ov_check(r, 3, 0x3808 + i, expect[i]);
			if (rc)
				return rc;
		}
	}
	rc = ov_setting(a, pat);
	if (rc) {
		r->output_step = 4;
		return rc;
	}
	usleep_range(1000, 1500);
	rc = ov_check(r, 5, pat >> 8, (u8)pat);
	if (rc)
		return rc;
	r->scenario[slot] = mode;
	r->frame_lines = slot == 3 ? ((expect[4] << 8) | expect[5]) : ((expect[6] << 8) | expect[7]);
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
	if (req.slot >= ARRAY_SIZE(ov_modes) || !(r->visible & BIT(req.slot)) || !r->held ||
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

	if (slot >= ARRAY_SIZE(ov_modes) || !r->held || r->held_slot != slot || r->owner != file)
		return -EACCES;
	if (on && !ov_stream_allowed(r))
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
