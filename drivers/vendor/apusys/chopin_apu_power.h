/* SPDX-License-Identifier: GPL-2.0 */
#ifndef CHOPIN_APU_POWER_H
#define CHOPIN_APU_POWER_H

int chopin_apu_power_init(void);
void chopin_apu_power_exit(void);
bool chopin_apu_power_is_top_on(void);

#endif /* CHOPIN_APU_POWER_H */
