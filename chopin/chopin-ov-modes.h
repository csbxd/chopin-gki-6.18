/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_OV_MODES_H
#define CHOPIN_OV_MODES_H
#include "chopin-sensor-modes.h"

/* The paired init tables clear different test generators. The OV64B40
 * generator is at 0x50c1. Its old 0x5081 helper always read back zero
 * on the rear module. OV16A1Q uses the 0x5081 register.
 */
static const u32 ov_chart_words[2] = { 0x50c101, 0x508109 };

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

#endif
