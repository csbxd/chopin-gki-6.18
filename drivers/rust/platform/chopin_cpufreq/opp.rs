// SPDX-License-Identifier: GPL-2.0-only
//! CPUFreq policy tables and the thermal bus callback.
use crate::{
    chopin_bus,
    cpufreq::{transient, Cluster},
    ffi,
    hw_traits::{HwError, HwResult},
    kmi, status, with_live, Controller,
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

static TABLES: [[b::cpufreq_frequency_table; 17]; 3] = [
    table(Cluster::Little),
    table(Cluster::Big),
    table(Cluster::Prime),
];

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
        (*policy).freq_table = TABLES[cluster as usize].as_ptr().cast_mut();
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
        let cap = with_live(|ctl| Ok(ctl.cap(Cluster::for_cpu((*policy).cpu)?)));
        match cap {
            Err(err) => err.to_errno(),
            Ok(max) => {
                (*policy).max = (*policy).max.min(max);
                (*policy).min = (*policy).min.min((*policy).max);
                ffi::cpufreq_generic_frequency_table_verify(policy)
            }
        }
    }
}

fn report(ctl: &Controller, cluster: Cluster, result: HwResult) -> HwResult {
    if let Some(err) = result.err().or(ctl.cleanup_error) {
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
        status(result)
    );
    result
}

pub(super) unsafe extern "C" fn target(policy: *mut b::cpufreq_policy, index: u32) -> i32 {
    // SAFETY: ->target_index is a sleepable callback on a live policy.
    let cpu = unsafe { (*policy).cpu };
    status(with_live(|ctl| {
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
    let result = with_live(|ctl| {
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
