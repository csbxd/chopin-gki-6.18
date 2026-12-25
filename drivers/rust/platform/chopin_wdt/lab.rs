// SPDX-License-Identifier: GPL-2.0-only
//! Lab-only feeder, platform sysfs attributes and late suspend handoff.
use super::*;
use crate::wdt_lab::{Feed, LabGuardState};
use core::{ffi::c_char, ptr};
use kmi::{sync::IrqLock, work::FreezableWork};

const _: () = assert!(profile::LAB);

pub(super) struct Policy {
    guard: IrqLock<LabGuardState>,
    feeder: FreezableWork,
}

// kernel_restart calls device_shutdown, which takes device locks. Hand it
// off to module-owned work: unbind can drain the device feeder under the
// device lock without waiting for a reboot that needs that same lock.
static REBOOT: Storage<FreezableWork> = Storage::zeroed();

fn now_ns() -> u64 {
    // CLOCK_BOOTTIME includes the interval when the workqueue was frozen.
    unsafe { b::ktime_get_with_offset(b::tk_offsets_TK_OFFS_BOOT) as u64 }
}

/// # Safety
/// `state` is initialized and pinned through this call. The closure runs
/// with local IRQs disabled and must not sleep.
unsafe fn locked<R>(
    state: *mut State,
    f: impl FnOnce(&mut LabGuardState, &mut Controller<'_>) -> R,
) -> R {
    unsafe {
        IrqLock::with(&raw mut (*state).policy.guard, |guard| {
            f(guard, &mut controller(state))
        })
    }
}

// Queue changes and policy changes share the lock. A sysfs write cannot
// push out an existing feed, or race a stale worker into rearming it.
unsafe fn update_work(state: *mut State, guard: &LabGuardState, resume: bool) {
    unsafe {
        let work = &raw mut (*state).policy.feeder;
        if let Some(ms) = guard.delay_ms(now_ns()) {
            let delay = b::__msecs_to_jiffies(ms);
            if resume {
                FreezableWork::schedule(work, delay);
            } else {
                FreezableWork::queue(work, delay);
            }
        } else {
            FreezableWork::cancel(work);
        }
    }
}

unsafe extern "C" fn reboot(_: *mut b::work_struct) {
    profile::lab_info!("boot_guard expired, requesting clean restart\n");
    // SAFETY: running in process context, holding no driver locks.
    unsafe { kernel_restart(ptr::null_mut()) };
}

unsafe extern "C" fn feed(work: *mut b::work_struct) {
    // SAFETY: only this embedded item is initialized with `feed`. Devres
    // prevents requeue and drains the callback before the allocation expires.
    unsafe {
        let state = kernel::container_of!(work, State, policy.feeder.delayed.work);
        let result: HwResult<Feed> = locked(state, |guard, w| {
            let action = guard.feed(w, now_ns())?;
            if let Feed::After(ms) = action {
                FreezableWork::queue(&raw mut (*state).policy.feeder, b::__msecs_to_jiffies(ms));
            }
            Ok(action)
        });
        match result {
            Ok(Feed::Restart) => FreezableWork::queue(REBOOT.ptr(), 0),
            Ok(_) => {}
            Err(err) => pr_err!("TOP-RGU feeder failed: {}\n", err.to_errno()),
        }
    }
}

unsafe extern "C" fn quiesce(data: *mut c_void) {
    let state = data.cast::<State>();
    // SAFETY: the device is still mapped. Disable requeue under the lock,
    // then wait outside it so a running callback can observe shutdown.
    unsafe {
        if let Err(err) = locked(state, |guard, w| guard.shutdown(w)) {
            pr_err!("TOP-RGU stop failed: {}\n", err.to_errno());
        }
        FreezableWork::drain(&raw mut (*state).policy.feeder);
    }
}

pub(super) unsafe fn probe(state: *mut State, dev: *mut b::device) -> i32 {
    // SAFETY: exclusive access before publication; devres teardown runs
    // after watchdog unregistration and before state or mapping release.
    unsafe {
        let guard = match LabGuardState::probe(&mut controller(state), now_ns()) {
            Ok(guard) => guard,
            Err(err) => return err.to_errno(),
        };
        (&raw mut (*state).policy.guard).write(IrqLock::new(guard));
        FreezableWork::init(&raw mut (*state).policy.feeder, feed);
        let rc = b::__devm_add_action(dev, Some(quiesce), state.cast(), c"chopin_wdt".as_ptr());
        if rc != 0 {
            quiesce(state.cast());
            return rc;
        }
        locked(state, |guard, _| update_work(state, guard, false));
        profile::lab_info!("TOP-RGU boot_guard armed\n");
        0
    }
}

pub(super) unsafe fn start(state: *mut State, sec: u32) -> HwResult {
    unsafe { locked(state, |guard, w| guard.user_timer(w, Some(sec))) }
}

pub(super) unsafe fn stop(state: *mut State) -> HwResult {
    unsafe { locked(state, |guard, w| guard.user_timer(w, None)) }
}

pub(super) unsafe fn ping(state: *mut State) -> HwResult {
    unsafe { locked(state, |_, w| w.ping()) }
}

pub(super) unsafe fn set_timeout(state: *mut State, sec: u32) -> HwResult {
    unsafe { locked(state, |guard, w| guard.set_timeout(w, sec)) }
}

unsafe extern "C" fn suspend_noirq(dev: *mut b::device) -> i32 {
    // The feeder is frozen by this phase. No synchronous cancellation here.
    unsafe {
        let state = p::dev_get_drvdata(dev).cast();
        status(locked(state, |guard, w| guard.suspend_noirq(w)))
    }
}

unsafe extern "C" fn resume_noirq(dev: *mut b::device) -> i32 {
    unsafe {
        let state = p::dev_get_drvdata(dev).cast();
        status(locked(state, |guard, w| {
            guard.resume_noirq(w)?;
            update_work(state, guard, true);
            Ok(())
        }))
    }
}

pub(super) static PM: b::dev_pm_ops = b::dev_pm_ops {
    suspend_noirq: Some(suspend_noirq),
    resume_noirq: Some(resume_noirq),
    freeze_noirq: Some(suspend_noirq),
    thaw_noirq: Some(resume_noirq),
    poweroff_noirq: Some(suspend_noirq),
    restore_noirq: Some(resume_noirq),
    // SAFETY: remaining callbacks and reserved words may be zero.
    ..unsafe { mem::zeroed() }
};

pub(super) unsafe extern "C" fn shutdown(pdev: *mut b::platform_device) {
    unsafe { quiesce(p::platform_get_drvdata(pdev)) };
}

static BOOT: Storage<b::device_attribute> = Storage::zeroed();
static SUSPEND: Storage<b::device_attribute> = Storage::zeroed();
static ATTRS: Storage<[*mut b::attribute; 3]> = Storage::zeroed();
static GROUP: Storage<b::attribute_group> = Storage::zeroed();
static GROUPS: Storage<[*const b::attribute_group; 2]> = Storage::zeroed();

unsafe extern "C" fn show(
    dev: *mut b::device,
    attr: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    // SAFETY: dev_groups pins the binding for each sysfs callback.
    unsafe {
        let state = p::dev_get_drvdata(dev).cast();
        let value = locked(state, |guard, _| {
            if attr == BOOT.ptr() {
                u32::from(guard.boot_guard_active())
            } else {
                guard.suspend_guard_sec()
            }
        });
        sysfs_emit(buf, c"%u\n".as_ptr(), value) as isize
    }
}

unsafe extern "C" fn store(
    dev: *mut b::device,
    attr: *mut b::device_attribute,
    buf: *const c_char,
    count: usize,
) -> isize {
    // SAFETY: sysfs supplies a trailing NUL and removes dev_groups before
    // driver teardown. Parse outside the register lock.
    unsafe {
        let mut value = 0;
        let rc = b::kstrtouint(buf, 10, &mut value);
        if rc != 0 {
            return rc as isize;
        }
        let state = p::dev_get_drvdata(dev).cast();
        let result: HwResult = locked(state, |guard, w| {
            if attr == BOOT.ptr() {
                guard.set_boot_guard(w, value, now_ns())?;
            } else {
                guard.set_suspend_guard(w, value)?;
            }
            update_work(state, guard, false);
            Ok(())
        });
        result.map_or_else(|err| err.to_errno() as isize, |()| count as isize)
    }
}

pub(super) unsafe fn setup(drv: *mut b::platform_driver) {
    // SAFETY: static storage, initialized once before platform registration.
    unsafe {
        FreezableWork::init(REBOOT.ptr(), reboot);
        for (entry, name) in [
            (BOOT.ptr(), c"boot_guard"),
            (SUSPEND.ptr(), c"suspend_guard_sec"),
        ] {
            (*entry).attr.name = name.as_ptr();
            (*entry).attr.mode = 0o644;
            (*entry).show = Some(show);
            (*entry).store = Some(store);
        }
        ATTRS.ptr().write([
            &raw mut (*BOOT.ptr()).attr,
            &raw mut (*SUSPEND.ptr()).attr,
            ptr::null_mut(),
        ]);
        (*GROUP.ptr()).attrs = ATTRS.ptr().cast();
        GROUPS.ptr().write([GROUP.ptr(), ptr::null()]);
        (*drv).driver.dev_groups = GROUPS.ptr().cast();
    }
}

pub(super) unsafe fn teardown() {
    // SAFETY: platform unregister has drained all producers and released
    // the device locks needed by kernel_restart.
    unsafe { FreezableWork::drain(REBOOT.ptr()) };
}
