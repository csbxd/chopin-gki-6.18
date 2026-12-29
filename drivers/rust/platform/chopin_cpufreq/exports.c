// SPDX-License-Identifier: GPL-2.0-only
#include <linux/export.h>
#include <linux/smp.h>
#include <linux/spinlock.h>
#include <linux/chopin_cpufreq.h>
EXPORT_SYMBOL_GPL(chopin_vmd1_pmic_restore);
EXPORT_SYMBOL_GPL(chopin_md_crystal_present);
EXPORT_SYMBOL_GPL(chopin_cpufreq_verify_gpu);

unsigned int chopin_cpufreq_smp_id(void);
void chopin_cpufreq_spin_init(raw_spinlock_t *lock);

unsigned int chopin_cpufreq_smp_id(void)
{
	return raw_smp_processor_id();
}

void chopin_cpufreq_spin_init(raw_spinlock_t *lock)
{
	raw_spin_lock_init(lock);
}
