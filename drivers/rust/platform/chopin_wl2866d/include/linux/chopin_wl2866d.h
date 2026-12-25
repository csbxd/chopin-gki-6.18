/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CHOPIN_WL2866D_H
#define _LINUX_CHOPIN_WL2866D_H
#include <linux/types.h>
int chopin_wl2866d_set(u32 chip, u32 ldo, bool on);
int chopin_wl2866d_set_voltage(u32 chip, u32 ldo, u32 min_uV, u32 max_uV);
int chopin_wl2866d2_dvdd2_set(bool on);
#endif
