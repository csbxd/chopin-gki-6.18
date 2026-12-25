/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CHOPIN_MFG_H
#define _LINUX_CHOPIN_MFG_H
#include <linux/types.h>
int chopin_mfg_power_on(void);
int chopin_mfg_power_off(void);
u32 chopin_mfg_get_cur_freq(void);
u32 chopin_mfg_get_cur_volt(void);
#endif
