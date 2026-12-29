// SPDX-License-Identifier: GPL-2.0-only
//! NOHZ can leave schedutil at the last busy OPP after the final tick.
use crate::{cpufreq::A78Sample, kmi::work::FreezableWork, State, LIVE, LOCK};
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

unsafe fn check(s: *mut State, first: u32, last: u32, busy: &mut u16) -> bool {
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
        let mut retry = None;
        if !p.is_null() {
            b::down_write(&raw mut (*p).rwsem);
            retry = check_locked(s, p, first, last, busy);
            b::up_write(&raw mut (*p).rwsem);
            b::cpufreq_cpu_put(p);
        }
        // Offline and non-schedutil policies have no valid baseline. A
        // temporary floor only disarms the stale-vote check.
        if retry != Some(true) {
            for cpu in first..=last {
                if let Some(sample) = (&mut (*s).samples).get_mut(cpu.saturating_sub(4) as usize) {
                    if retry.is_none() {
                        *sample = A78Sample::default();
                    } else {
                        sample.at_floor();
                    }
                }
            }
        }
        retry.unwrap_or(false)
    }
}

unsafe fn check_locked(
    s: *mut State,
    p: *mut b::cpufreq_policy,
    first: u32,
    last: u32,
    busy: &mut u16,
) -> Option<bool> {
    // SAFETY: policy rwsem held. Only this work item owns the four samples.
    unsafe {
        let governor = (*p).governor;
        let mask = (*p).cpus[0].bits[0];
        if mask == 0
            || (*p).driver_data != s.cast()
            || governor.is_null()
            || !(*governor).name.starts_with(b"schedutil\0")
        {
            return None;
        }
        let above_floor = ptr::read_volatile(&raw const (*p).cur) > (*p).cpuinfo.min_freq;
        let mut idle = above_floor;
        for cpu in first..=last {
            let sample = (&mut (*s).samples).get_mut(cpu.saturating_sub(4) as usize)?;
            if mask & (1usize << cpu) == 0 {
                *sample = A78Sample::default();
                continue;
            }
            let mut wall = 0;
            let slept = b::get_cpu_idle_time(cpu, &mut wall, 1);
            let available = above_floor && b::available_idle_cpu(cpu as i32) != 0;
            let (load, quiet) = sample.observe(wall, slept, above_floor, available);
            *busy = busy.saturating_add(load);
            idle &= quiet;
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
        Some(ptr::read_volatile(&raw const (*p).cur) > (*p).cpuinfo.min_freq)
    }
}

pub(super) unsafe extern "C" fn sample(_: *mut b::work_struct) {
    let s = LIVE.load(Ordering::Acquire);
    if s.is_null() {
        return;
    }
    // SAFETY: stop prevents requeue under LOCK before draining this callback.
    unsafe {
        // Only this work item reads/writes the samples. Drop every
        // pre-suspend baseline before re-enabling the multicore budget.
        let resumed = LOCK.with(|| core::mem::take(&mut (*s).efficiency.reset_samples));
        if resumed {
            (*s).samples = [A78Sample::default(); 4];
        }
        let mut busy = 0;
        let retry = check(s, 7, 7, &mut busy) | check(s, 4, 6, &mut busy);
        if !retry {
            // No A78 policy will keep this worker running. End the burst
            // now, even if LITTLE activity or DDR recovery schedules a poll.
            (*s).samples = [A78Sample::default(); 4];
            busy = 0;
        }
        let at = crate::efficiency::now_ms();
        let temps = if crate::tuning::boot_ready() && LOCK.with(|| (*s).efficiency.qualified) {
            crate::efficiency::temperatures()
        } else {
            None
        };
        let refresh = LOCK.with(|| {
            if !(*s).running {
                return false;
            }
            let ctl = &mut (*s).controller;
            let active = retry || (*s).efficiency.track_little(ctl.current()[0]);
            let (refresh, pending) = (*s).efficiency.sample(ctl, busy, active, at, temps);
            if let Err(err) = (*s).ddr.check_peak() {
                pr_warn!("DVFSRC peak DDR floor unconfirmed rc={}\n", err.to_errno());
            }
            if active || pending || (*s).ddr.pending() {
                queue(s);
            }
            refresh
        });
        // cpufreq_update_policy may synchronously call ->target.
        if refresh || resumed {
            crate::efficiency::refresh();
        }
    }
}
pub(super) unsafe fn stop(s: *mut State) {
    unsafe {
        LOCK.with(|| (*s).running = false);
        FreezableWork::drain(&raw mut (*s).idle);
        LOCK.with(|| {
            if let Err(e) = (*s).controller.set_trim(0) {
                pr_err!("CPU nominal voltage recovery failed {}\n", e.to_errno());
            }
        });
    }
}

// Temporary boot-only protection against deep PSCI entry during concurrent
// online CPU, DVFS and display initialization. This is not a frequency vote.
// Removing it leaves runtime cpuidle, thermal governors and s2idle unchanged.
unsafe fn remove_latency(s: *mut State) {
    // SAFETY: probe publishes the request before queueing its only worker;
    // unbind synchronously drains that worker before inspecting the request.
    unsafe {
        let request = &raw mut (*s).boot_latency;
        if b::cpu_latency_qos_request_active(request) {
            b::cpu_latency_qos_remove_request(request);
            crate::kmi::profile::lab_info!("boot latency request released\n");
        }
    }
}

unsafe extern "C" fn expire(work: *mut b::work_struct) {
    // SAFETY: work is the pinned embedded item, drained before devres teardown.
    unsafe {
        remove_latency(kernel::container_of!(work, State, boot_expiry.delayed.work));
    }
}

pub(super) unsafe fn boot_begin(s: *mut State) {
    // SAFETY: called once on a successful probe, after the last error path.
    unsafe {
        let work = &raw mut (*s).boot_expiry;
        FreezableWork::init(work, expire);
        let now = b::ktime_get_with_offset(b::tk_offsets_TK_OFFS_BOOT) as u64;
        let ms = crate::cpufreq::boot_latency_ms(now);
        if ms != 0 {
            b::cpu_latency_qos_add_request(&raw mut (*s).boot_latency, 0);
            crate::kmi::profile::lab_info!("boot latency request {} ms\n", ms);
            if !crate::kmi::work::queue_freezable_delayed_work(
                &raw mut (*work).delayed,
                b::__msecs_to_jiffies(ms),
            ) {
                // Never leave the restriction in place without an expiry.
                remove_latency(s);
            }
        }
    }
}

pub(super) unsafe fn boot_end(s: *mut State) {
    // SAFETY: no path requeues this item. Drain is outside driver locks.
    unsafe {
        FreezableWork::drain(&raw mut (*s).boot_expiry);
        remove_latency(s);
    }
}
