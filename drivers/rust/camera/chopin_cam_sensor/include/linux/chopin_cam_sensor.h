/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CHOPIN_CAM_SENSOR_H
#define _LINUX_CHOPIN_CAM_SENSOR_H
#include <linux/types.h>
int chopin_cam_sensor_get_active(void);
int chopin_cam_sensor_mclk_set(u32 slot, bool on, u32 rate_hz);
int chopin_cam_sensor_power_set(u32 slot, bool on);
int chopin_cam_sensor_name(u32 slot, u8 *out);
#endif
