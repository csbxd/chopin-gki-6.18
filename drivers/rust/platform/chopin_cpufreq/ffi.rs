// SPDX-License-Identifier: GPL-2.0-only
//! Narrow C-ABI declarations used by the Rust CPUFreq implementation.
use kernel::bindings as b;
#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn cpu_pm_register_notifier(nb: *mut b::notifier_block) -> i32;
    pub(crate) fn cpu_pm_unregister_notifier(nb: *mut b::notifier_block) -> i32;
    pub(crate) fn chopin_cpufreq_smp_id() -> u32;
    pub(crate) fn chopin_cpufreq_spin_init(lock: *mut b::raw_spinlock_t);
    pub(crate) fn _raw_spin_lock_irqsave(lock: *mut b::raw_spinlock_t) -> usize;
    pub(crate) fn _raw_spin_unlock_irqrestore(lock: *mut b::raw_spinlock_t, flags: usize);
    pub(crate) fn cpufreq_register_driver(driver: *mut b::cpufreq_driver) -> i32;
    pub(crate) fn cpufreq_unregister_driver(driver: *mut b::cpufreq_driver);
    pub(crate) fn cpufreq_update_policy(cpu: u32);
    pub(crate) fn cpufreq_generic_frequency_table_verify(
        policy: *mut b::cpufreq_policy_data,
    ) -> i32;
}
