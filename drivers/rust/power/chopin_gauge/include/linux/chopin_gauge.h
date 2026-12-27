/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CHOPIN_GAUGE_H
#define _LINUX_CHOPIN_GAUGE_H
#include <linux/types.h>

struct chopin_gauge_snapshot {
	bool ready;
	bool authenticated;
	bool charging;
	bool fastcharge_mode;
	s32 voltage_mv;
	s32 current_ma;
	s32 temperature_decic;
	s32 capacity;
	s32 raw_soc;
	s32 full_charge_capacity_mah;
	s32 remaining_capacity_mah;
	s32 cycle_count;
	s32 soh;
};
int chopin_gauge_get_snapshot(struct chopin_gauge_snapshot *snapshot);
int chopin_gauge_get_pps_snapshot(struct chopin_gauge_snapshot *snapshot);
int chopin_gauge_set_fastcharge_mode(bool enable);
int chopin_gauge_set_charging_state(bool charging);
bool chopin_gauge_is_ready(void);
bool chopin_battery_authenticated(void);
int chopin_battery_sample(int *mv, int *ma, int *soc, int *temp);
#endif
