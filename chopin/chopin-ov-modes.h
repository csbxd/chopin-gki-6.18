/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_OV_MODES_H
#define CHOPIN_OV_MODES_H
#include "chopin-sensor-modes.h"

/* Test-pattern (chart) and normal (live) register words per sensor slot:
 *   0: OV64B40 (0x50c1 = 0x01 chart / 0x00 live)
 *   1: OV16A1Q (0x5081 = 0x09 chart / 0x00 live)
 *   2: GC02M1  (page 1, 0x8c = 0x11 chart / 0x10 live)
 *   3: IMX355  (0x0601 = 0x02 chart / 0x00 live)
 */
static const u32 ov_chart_words[4] = { 0x50c101, 0x508109, 0x8c11, 0x060102 };
static const u32 ov_live_words[4] = { 0x50c100, 0x508100, 0x8c10, 0x060100 };

/* GC02M1 init already sets its single 1600x1200 mode in standby. */
static const u32 mode_gc02m1sunny_standby[] = { 0xfe00, 0x3e00 };

struct ov_table {
	const u32 *regs;
	u32 count;
};
#define MODE_TABLE(m) { .regs = mode_##m, .count = ARRAY_SIZE(mode_##m) }
static const struct ov_table ov_modes[4][11] = {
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
	}, {
		MODE_TABLE(gc02m1sunny_standby),
		MODE_TABLE(gc02m1sunny_standby),
		MODE_TABLE(gc02m1sunny_standby),
		MODE_TABLE(gc02m1sunny_standby),
		MODE_TABLE(gc02m1sunny_standby),
	}, {
		MODE_TABLE(imx355sunny_preview),
		MODE_TABLE(imx355sunny_capture),
		MODE_TABLE(imx355sunny_normal_video),
		MODE_TABLE(imx355sunny_preview),
		MODE_TABLE(imx355sunny_preview),
		MODE_TABLE(imx355sunny_custom1),
		MODE_TABLE(imx355sunny_custom2),
		MODE_TABLE(imx355sunny_custom1),
	}
};
#undef MODE_TABLE

#endif
