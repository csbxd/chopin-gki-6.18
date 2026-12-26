// SPDX-License-Identifier: GPL-2.0-only
//! NOHZ can leave schedutil at the last busy OPP after the final tick.
use crate::{cpufreq::IdleSample, kmi::work::FreezableWork, State, LIVE, LOCK};
use core::{mem, ptr, sync::atomic::Ordering};
use kernel::{bindings as b, prelude::*};

// Called under LOCK. Pin to CPU0 so sampling never wakes its own subjects.
pub(super) unsafe fn queue(s: *mut State) {
    unsafe {
        if (*s).running {
            b::queue_delayed_work_on(
                0,
                b::system_freezable_wq,
                &raw mut (*s).idle.delayed,
                b::__msecs_to_jiffies(200).saturating_add(1),
            );
        }
    }
}

unsafe fn check(s: *mut State, first: u32, last: u32) -> bool {
    // SAFETY: caller drains work before unregister. Hold a reference through
    // hotplug and the policy write semaphore while examining active CPUs.
    unsafe {
        let mut p = ptr::null_mut();
        for cpu in first..=last {
            p = b::cpufreq_cpu_get(cpu);
            if !p.is_null() {
                break;
            }
        }
        if p.is_null() {
            return false;
        }
        b::down_write(&raw mut (*p).rwsem);
        let retry = check_locked(s, p, first, last);
        b::up_write(&raw mut (*p).rwsem);
        b::cpufreq_cpu_put(p);
        retry
    }
}

unsafe fn check_locked(s: *mut State, p: *mut b::cpufreq_policy, first: u32, last: u32) -> bool {
    // SAFETY: policy rwsem held. Only this work item owns the four samples.
    unsafe {
        let governor = (*p).governor;
        let mask = (*p).cpus[0].bits[0];
        if mask == 0
            || (*p).driver_data != s.cast()
            || governor.is_null()
            || !(*governor).name.starts_with(b"schedutil\0")
            || ptr::read_volatile(&raw const (*p).cur) <= (*p).cpuinfo.min_freq
        {
            return false;
        }
        let mut idle = true;
        for cpu in first..=last {
            let Some(sample) = (&mut (*s).samples).get_mut(cpu.saturating_sub(4) as usize) else {
                return false;
            };
            if mask & (1usize << cpu) == 0 {
                *sample = IdleSample::default();
                continue;
            }
            let mut wall = 0;
            let slept = b::get_cpu_idle_time(cpu, &mut wall, 1);
            idle &= sample.update(wall, slept, b::available_idle_cpu(cpu as i32) != 0);
        }
        if idle && ptr::read_volatile(&raw const (*p).cur) > (*p).min {
            // schedutil serializes limits with its own work_lock. Keep the
            // transient QoS request pinned until the original limits return.
            let mut limit: b::freq_qos_request = mem::zeroed();
            if b::freq_qos_add_request(
                &raw mut (*p).constraints,
                &mut limit,
                b::freq_qos_req_type_FREQ_QOS_MAX,
                (*p).min as i32,
            ) >= 0
            {
                b::refresh_frequency_limits(p);
                b::freq_qos_remove_request(&mut limit);
                b::refresh_frequency_limits(p);
            }
        }
        ptr::read_volatile(&raw const (*p).cur) > (*p).cpuinfo.min_freq
    }
}

pub(super) unsafe extern "C" fn sample(_: *mut b::work_struct) {
    let s = LIVE.load(Ordering::Acquire);
    if s.is_null() {
        return;
    }
    // SAFETY: stop prevents requeue under LOCK before draining this callback.
    unsafe {
        let retry = check(s, 7, 7) | check(s, 4, 6);
        LOCK.with(|| {
            if let Err(err) = (*s).ddr.check_peak() {
                pr_warn!("DVFSRC peak DDR floor unconfirmed rc={}\n", err.to_errno());
            }
            if retry || (*s).ddr.pending() {
                queue(s);
            }
        });
    }
}
pub(super) unsafe fn stop(s: *mut State) {
    unsafe {
        LOCK.with(|| (*s).running = false);
        FreezableWork::drain(&raw mut (*s).idle);
    }
}
