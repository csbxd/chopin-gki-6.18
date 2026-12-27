// SPDX-License-Identifier: GPL-2.0-only
//! CPUFreq policy tables and the thermal bus callback.
use crate::{
    chopin_bus,
    cpufreq::{transient, Cluster},
    ffi,
    hw_traits::{HwError, HwResult},
    kmi, status, with_live, with_transition, Controller,
};
use kernel::{bindings as b, prelude::*};

const fn table(cluster: Cluster) -> [b::cpufreq_frequency_table; 17] {
    let mut entries = [b::cpufreq_frequency_table {
        frequency: b::CPUFREQ_TABLE_END as u32,
        driver_data: 0,
        flags: 0,
    }; 17];
    let mut i = 0;
    while i < 16 {
        entries[i].frequency = cluster.table()[i].khz;
        entries[i].driver_data = cluster.table()[i].selector as u32;
        i += 1;
    }
    entries
}

// Writable storage: Linux 6.18 em_cpufreq_update_efficiencies() writes
// CPUFREQ_INEFFICIENT_FREQ into policy->freq_table[i].flags in place.
static TABLES: kmi::sync::Storage<[[b::cpufreq_frequency_table; 17]; 3]> =
    kmi::sync::Storage::zeroed();

pub(super) unsafe extern "C" fn init(policy: *mut b::cpufreq_policy) -> i32 {
    // SAFETY: CPUFreq provides an exclusive policy and the board has CPUs 0..7.
    unsafe {
        let Ok(cluster) = Cluster::for_cpu((*policy).cpu) else {
            return HwError::Invalid.to_errno();
        };
        let cpus = kernel::cpumask::Cpumask::as_mut_ref((*policy).cpus.as_mut_ptr());
        for cpu in 0..8 {
            let id = kernel::cpu::CpuId::from_u32_unchecked(cpu);
            if Cluster::for_cpu(cpu) == Ok(cluster) {
                cpus.set(id);
            } else {
                cpus.clear(id);
            }
        }
        (*policy).driver_data = crate::LIVE
            .load(core::sync::atomic::Ordering::Acquire)
            .cast();
        let slot = &mut (*TABLES.ptr())[cluster as usize];
        *slot = table(cluster);
        (*policy).freq_table = slot.as_mut_ptr();
        (*policy).cpuinfo.min_freq = cluster.table()[0].khz;
        (*policy).cpuinfo.max_freq = cluster.table()[15].khz;
        (*policy).cpuinfo.transition_latency = 1000;
        (*policy).transition_delay_us = 1000;
        0
    }
}

pub(super) unsafe extern "C" fn verify(policy: *mut b::cpufreq_policy_data) -> i32 {
    // SAFETY: CPUFreq supplies its private copy of the proposed limits.
    unsafe {
        let cap = with_live(|ctl| {
            Ok(ctl.limits(
                Cluster::for_cpu((*policy).cpu)?,
                (*policy).min,
                (*policy).max,
            ))
        });
        match cap {
            Err(err) => err.to_errno(),
            Ok((min, max)) => {
                (*policy).max = max;
                (*policy).min = min;
                ffi::cpufreq_generic_frequency_table_verify(policy)
            }
        }
    }
}

fn report(ctl: &Controller, cluster: Cluster, result: HwResult) -> HwResult {
    // Both callers hold the transition mutex, after all IRQ-off operations.
    static ERROR: kmi::sync::Storage<[u64; 3]> = kmi::sync::Storage::zeroed();
    let error = result.err().or(ctl.cleanup_error);
    let deadlines = if error.is_some() {
        ERROR.ptr()
    } else if kmi::profile::LAB {
        static SUCCESS: kmi::sync::Storage<[u64; 3]> = kmi::sync::Storage::zeroed();
        SUCCESS.ptr()
    } else {
        return result;
    };
    let due = unsafe {
        crate::cpufreq::log_due(
            &mut (*deadlines)[cluster as usize],
            b::ktime_get_mono_fast_ns(),
        )
    };
    if !due {
        return result;
    }
    if let Some(err) = error {
        if !transient(err) {
            pr_err!(
                "cluster={} stage={} rc={}\n",
                cluster as usize,
                ctl.stage,
                err.to_errno()
            );
        }
    }
    kmi::profile::lab_info!(
        "DVFS cluster={} current={} cap={} stage={} rc={}\n",
        cluster as usize,
        ctl.current()[cluster as usize],
        ctl.cap(cluster),
        ctl.stage,
        status(error.map_or(Ok(()), Err))
    );
    result
}

pub(super) unsafe extern "C" fn target(policy: *mut b::cpufreq_policy, index: u32) -> i32 {
    // SAFETY: ->target_index is a sleepable callback on a live policy.
    let cpu = unsafe { (*policy).cpu };
    status(with_transition(|ctl| {
        let cluster = Cluster::for_cpu(cpu)?;
        let result = ctl.target(cluster, index as usize);
        report(ctl, cluster, result)
    }))
}

unsafe extern "C" fn set_cap(id: i32, max: i32) -> i32 {
    let cluster = match id {
        0 => Cluster::Little,
        1 => Cluster::Big,
        2 => Cluster::Prime,
        _ => return HwError::Invalid.to_errno(),
    };
    let result = with_transition(|ctl| {
        let result = ctl.set_cap(cluster, max);
        report(ctl, cluster, result)
    });
    // SAFETY: the bus drains calls before CPUFreq unregister. Refresh outside
    // LOCK: Linux reads ->get and re-enters ->verify and possibly ->target_index.
    // This also lifts the governor's limit when the thermal vote is removed.
    unsafe { ffi::cpufreq_update_policy(cluster.first_cpu()) };
    status(result)
}

pub(super) static OPS: chopin_bus::Cpu = chopin_bus::Cpu {
    set_cluster_max: Some(set_cap),
};

// kernel::ffi uses usize for C unsigned long. The bindgen callback assignment
// and the Clang/Rust kCFI oracle both check the exact pointer types.
unsafe extern "C" fn active_power(dev: *mut b::device, power: *mut usize, freq: *mut usize) -> i32 {
    if dev.is_null() || power.is_null() || freq.is_null() {
        return HwError::Invalid.to_errno();
    }
    // SAFETY: EM supplies the registered CPU device and two writable words.
    unsafe {
        status(Cluster::for_cpu((*dev).id as u32).and_then(|c| {
            let (khz, uw) = c.active_power(*freq)?;
            *freq = khz as usize;
            *power = uw as usize;
            Ok(())
        }))
    }
}
pub(super) unsafe extern "C" fn register_em(policy: *mut b::cpufreq_policy) {
    // SAFETY: CPUFreq initialized the policy. EM copies the states during
    // registration and does not retain the callback descriptor.
    unsafe {
        let cpu = (*policy).cpu;
        let dev = b::get_cpu_device(cpu);
        if dev.is_null() || !Cluster::for_cpu(cpu).is_ok_and(Cluster::valid_energy) {
            pr_err!("EM invalid CPU or energy table for CPU {}\n", cpu);
            return;
        }
        if !b::em_pd_get(dev).is_null() {
            return;
        }
        let cb = b::em_data_callback {
            active_power: Some(active_power),
            get_cost: None,
        };
        let rc = b::em_dev_register_perf_domain(dev, 16, &cb, (*policy).cpus.as_ptr(), true);
        if rc != 0 || b::em_pd_get(dev).is_null() {
            pr_err!("EM registration failed CPU {} rc={}\n", cpu, rc);
        }
    }
}
