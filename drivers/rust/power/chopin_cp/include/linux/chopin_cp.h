/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CHOPIN_CP_H
#define _LINUX_CHOPIN_CP_H
#include <linux/types.h>

struct i2c_client;
struct chopin_cp_snapshot {
	bool present;
	bool enabled;
	bool master;
	u8 part;
	s32 vbus_mv;
	s32 vbat_mv;
	s32 ibus_ma;
	s32 ibat_ma;
	s32 vac_mv;
	s32 vout_mv;
	s32 tdie_deci_c;
	s32 tbus_deci_c;
	s32 tbat_deci_c;
	u8 alarm;
	u8 fault;
	u8 status;
	u8 watchdog;
};

int chopin_cp_master(struct i2c_client *client);
int chopin_cp_control(int mv, int vbat, bool dual, bool start, int max_ibat,
		      int *ibus, int *ibat, int *min_ibus, bool *reduce);
int chopin_cp_adc(u8 part, u8 reg, u16 word);
int chopin_cp_enable(bool master, bool enable);
int chopin_cp_get_snapshot(bool master, struct chopin_cp_snapshot *out);
u32 chopin_cp_faults(bool master);
int chopin_cp_reset(bool master);
void chopin_cp_shutdown(void);

#endif
