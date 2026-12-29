// SPDX-License-Identifier: GPL-2.0-only
//! CPUFreq policy tables and the thermal bus callback.
use crate::{
    chopin_bus,
    cpufreq::{energy, transient, Cluster},
    ffi,
    hw_traits::{Delay, HwError, HwResult},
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
        // A last-CPU offline drops policy->freq_table. The next ->init
        // reuses the policy without another ->register_em, so retain
        // Linux's in-place efficiency flags in our static per-cluster table.
        if slot[0].frequency == 0 {
            *slot = table(cluster);
        }
        (*policy).efficiencies_available = slot
            .iter()
            .any(|opp| opp.flags & b::CPUFREQ_INEFFICIENT_FREQ != 0);
        (*policy).freq_table = slot.as_mut_ptr();
        (*policy).cpuinfo.min_freq = cluster.table()[0].khz;
        (*policy).cpuinfo.max_freq = cluster.table()[15].khz;
        // PMIF and PLL work serialize across policies. Leave room in
        // each 120 Hz frame for a software transition while suppressing
        // within-frame reversals. PRIME responds to shorter bursts.
        (*policy).cpuinfo.transition_latency = 200_000; // ns
        (*policy).transition_delay_us = if crate::tuning::characterized() {
            match cluster {
                Cluster::Little | Cluster::Big => 7_000,
                Cluster::Prime => 4_000,
            }
        } else {
            4_000
        };
        // The slow path runs on a worker, and all policies share one controller.
        (*policy).dvfs_possible_from_any_cpu = true;
        // Snap inherited LK clocks here, where a persistent hardware error
        // can fail policy init normally. Linux BUG_ONs if its later initial
        // frequency check has to correct an unknown rate and that fails.
        let cpu = (*policy).cpu;
        let rate = crate::pll::get(cpu);
        match cluster.initial_index(rate) {
            Err(e) => e.to_errno(),
            Ok(None) => 0,
            Ok(Some(index)) => {
                let result = apply_target(cluster, index, true);
                if let Err(err) = result {
                    return err.to_errno();
                }
                let actual = crate::pll::get(cpu);
                if cluster.table().iter().any(|o| o.khz == actual) {
                    0
                } else {
                    HwError::Io.to_errno()
                }
            }
        }
    }
}

pub(super) unsafe extern "C" fn exit(policy: *mut b::cpufreq_policy) {
    // SAFETY: Linux serializes the last CPU's offline callback under the
    // policy write lock, after stopping the governor and before CPU poweroff.
    // Use the core transition path to keep statistics and arch scale in sync.
    unsafe {
        if (*policy).cpus[0].bits[0] != 0 || (*policy).freq_table.is_null() {
            return;
        }
        // Avoid changing hardware on registration unwind or driver removal.
        let running = with_live(|_| {
            let s = crate::LIVE.load(core::sync::atomic::Ordering::Acquire);
            Ok((*s).running)
        });
        if running != Ok(true) {
            return;
        }
        let rc = b::__cpufreq_driver_target(policy, (*policy).min, b::CPUFREQ_RELATION_L);
        if rc != 0 {
            pr_warn!(
                "offline CPU {} retained DVFS vote rc={}\n",
                (*policy).cpu,
                rc
            );
        }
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
    let Ok(cluster) = Cluster::for_cpu(cpu) else {
        return HwError::Invalid.to_errno();
    };
    status(apply_target(cluster, index as usize, false))
}

fn apply_target(cluster: Cluster, index: usize, initial: bool) -> HwResult {
    // Give PMIF and PLL parking contention time to clear outside LOCK.
    let mut retries = 4;
    loop {
        let mut registering = false;
        let result = with_transition(None, |ctl, running| {
            registering = initial || !running;
            let result = ctl.target(cluster, index);
            report(ctl, cluster, result)
        });
        if !registering || result != Err(HwError::Again) || retries == 0 {
            return result;
        }
        retries -= 1;
        crate::DelayUs.delay_us(50);
    }
}

/// Refresh through an online member, even when hotplug moved the policy.
pub(super) fn refresh(cluster: Cluster) {
    // SAFETY: these sleepable bus and procfs callbacks run outside LOCK.
    // Pin the online mask through cpufreq_update_policy's own policy lookup.
    unsafe {
        b::cpus_read_lock();
        let online = b::__cpu_online_mask.bits[0];
        for cpu in cluster.first_cpu()..8 {
            if Cluster::for_cpu(cpu) != Ok(cluster) {
                break;
            }
            if online & (1usize << cpu) != 0 {
                ffi::cpufreq_update_policy(cpu);
                break;
            }
        }
        b::cpus_read_unlock();
    }
}

unsafe extern "C" fn set_cap(id: i32, max: i32) -> i32 {
    let cluster = match id {
        0 => Cluster::Little,
        1 => Cluster::Big,
        2 => Cluster::Prime,
        _ => return HwError::Invalid.to_errno(),
    };
    let result = with_transition(Some((cluster, max)), |ctl, _| {
        let result = ctl.enforce_cap(cluster);
        report(ctl, cluster, result)
    });
    // Refresh outside LOCK. Linux re-enters ->verify and possibly ->target_index.
    refresh(cluster);
    status(result)
}

pub(super) static OPS: chopin_bus::Cpu = chopin_bus::Cpu {
    set_cluster_max: Some(set_cap),
};

// kernel::ffi uses usize for C unsigned long. The bindgen callback assignment
// and the Clang/Rust kCFI oracle both check the exact pointer types.
unsafe extern "C" fn active_power<const CHARACTERIZED: bool>(
    dev: *mut b::device,
    power: *mut usize,
    freq: *mut usize,
) -> i32 {
    if dev.is_null() || power.is_null() || freq.is_null() {
        return HwError::Invalid.to_errno();
    }
    // SAFETY: EM supplies the registered CPU device and two writable words.
    unsafe {
        status(Cluster::for_cpu((*dev).id as u32).and_then(|c| {
            let (khz, uw) = if CHARACTERIZED {
                energy::active_power(c, *freq)
            } else {
                c.active_power(*freq)
            }?;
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
        // Keep one board selection for validation and all 16 callbacks.
        let characterized = crate::tuning::characterized();
        let valid = if characterized {
            energy::valid_energy
        } else {
            Cluster::valid_energy
        };
        if dev.is_null() || !Cluster::for_cpu(cpu).is_ok_and(valid) {
            pr_err!("EM invalid CPU or energy table for CPU {}\n", cpu);
            return;
        }
        if !b::em_pd_get(dev).is_null() {
            return;
        }
        let cb = b::em_data_callback {
            active_power: Some(if characterized {
                active_power::<true>
            } else {
                active_power::<false>
            }),
            get_cost: None,
        };
        // Match cpufreq_register_em_with_opp(). A temporarily offline
        // sibling belongs to the same domain even at initial registration.
        let rc =
            b::em_dev_register_perf_domain(dev, 16, &cb, (*policy).related_cpus.as_ptr(), true);
        if rc != 0 || b::em_pd_get(dev).is_null() {
            pr_err!("EM registration failed CPU {} rc={}\n", cpu, rc);
        }
    }
}
