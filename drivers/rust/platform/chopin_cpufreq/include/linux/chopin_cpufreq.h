/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CHOPIN_CPUFREQ_H
#define _LINUX_CHOPIN_CPUFREQ_H
#include <linux/types.h>
void chopin_vmd1_pmic_restore(void);
bool chopin_md_crystal_present(void);
int chopin_cpufreq_verify_gpu(u32 vgpu_uv, u32 vsram_uv);
#endif
