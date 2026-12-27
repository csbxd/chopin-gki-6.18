// SPDX-License-Identifier: GPL-2.0-only
//! TOP-RGU v2. Kernel ownership yields to an explicit /dev/watchdog user.
use super::*;
use kmi::{sync::IrqLock, work};
use wdt::Kicker;

const _: () = assert!(!profile::LAB);
const CORES: usize = 8;
const PERIOD_MS: u32 = 15_000;

#[repr(C)]
struct Check {
    work: b::work_struct,
    state: *mut State,
    cpu: u8,
}

#[derive(Default)]
struct Owner {
    kernel: bool,
    paused: bool,
    user: bool,
    fired: bool,
    round: Kicker,
}

impl Owner {
    fn feeding(&self) -> bool {
        self.kernel && !self.paused && !self.user && !self.fired
    }
}

pub(super) struct Policy {
    owner: IrqLock<Owner>,
    tick: b::delayed_work,
    checks: [Check; CORES],
}

pub(super) unsafe fn setup(_: *mut b::platform_driver) {}
pub(super) unsafe fn teardown() {}

// Devres keeps the state pinned. The same raw lock serializes ownership,
// requeue and register writes. Never wait for a worker with the lock held.
unsafe fn locked<T>(s: *mut State, f: impl FnOnce(&mut Owner, &mut Controller<'_>) -> T) -> T {
    unsafe { IrqLock::with(&raw mut (*s).policy.owner, |o| f(o, &mut controller(s))) }
}

unsafe fn schedule(s: *mut State) {
    unsafe {
        b::queue_delayed_work_on(
            b::wq_misc_consts_WORK_CPU_UNBOUND as _,
            b::system_highpri_wq,
            &raw mut (*s).policy.tick,
            b::__msecs_to_jiffies(PERIOD_MS),
        );
    }
}

unsafe extern "C" fn check(w: *mut b::work_struct) {
    unsafe {
        let item = w.cast::<Check>();
        locked((*item).state, |owner, hw| {
            if owner.feeding() && owner.round.ack((*item).cpu) && hw.ping().is_err() {
                pr_err!("TOP-RGU reload failed\n");
            }
        });
    }
}

unsafe extern "C" fn tick(w: *mut b::work_struct) {
    unsafe {
        let s = kernel::container_of!(w, State, policy.tick.work);
        // Pin the online snapshot only for submission. No synchronous
        // cross-CPU calls, and no CPU hotplug lock held while waiting.
        b::cpus_read_lock();
        let online = b::__cpu_online_mask.bits[0] as u8;
        locked(s, |o, _| {
            if !o.feeding() {
                return;
            }
            if o.round.begin(online) {
                let items = (&raw mut (*s).policy.checks).cast::<Check>();
                for cpu in 0..CORES {
                    if online & (1 << cpu) != 0 {
                        b::queue_work_on(
                            cpu as i32,
                            b::system_highpri_wq,
                            &raw mut (*items.add(cpu)).work,
                        );
                    }
                }
            }
            schedule(s);
        });
        b::cpus_read_unlock();
    }
}

unsafe extern "C" fn bark(irq: i32, data: *mut c_void) -> b::irqreturn {
    unsafe {
        kmi::irq::disable_irq_nosync(irq as u32);
        let missing = locked(data.cast(), |o, _| {
            o.fired = true;
            o.round.pending()
        });
        pr_err!(
            "TOP-RGU first timeout, missing CPU mask {}\n",
            u32::from(missing)
        );
    }
    b::irqreturn::IRQ_HANDLED
}

unsafe fn drain(s: *mut State) {
    unsafe {
        work::cancel_delayed_work_sync(&raw mut (*s).policy.tick);
        let items = (&raw mut (*s).policy.checks).cast::<Check>();
        for cpu in 0..CORES {
            b::cancel_work_sync(&raw mut (*items.add(cpu)).work);
        }
    }
}

unsafe fn resume_owner(s: *mut State) -> HwResult {
    unsafe {
        locked(s, |o, hw| {
            o.paused = false;
            o.round = Kicker::default();
            if o.user {
                hw.start((*s).wdd.timeout)?;
            } else if o.feeding() {
                hw.start_kicker()?;
                schedule(s);
            }
            Ok(())
        })
    }
}

unsafe extern "C" fn quiesce(data: *mut c_void) {
    unsafe {
        let s = data.cast::<State>();
        let _ = locked(s, |o, hw| {
            o.kernel = false;
            o.paused = true;
            hw.stop()
        });
        drain(s);
    }
}

pub(super) unsafe fn probe(s: *mut State, dev: *mut b::device) -> i32 {
    unsafe {
        if let Err(e) = controller(s).stop() {
            return e.to_errno();
        }
        let mut enabled = 1;
        kmi::of::of_property_read_u32((*dev).of_node, c"apwdt_en".as_ptr(), &mut enabled);
        let kernel = enabled == 1 && b::__cpu_possible_mask.bits[0] == 0xff;
        (&raw mut (*s).policy.owner).write(IrqLock::new(Owner {
            kernel,
            ..Owner::default()
        }));
        work::init_delayed_work(&raw mut (*s).policy.tick, tick);
        let items = (&raw mut (*s).policy.checks).cast::<Check>();
        for cpu in 0..CORES {
            let item = items.add(cpu);
            (*item).cpu = cpu as u8;
            (*item).state = s;
            b::init_work_with_key(
                &raw mut (*item).work,
                Some(check),
                false,
                c"mtk_wdk".as_ptr(),
                core::ptr::null_mut(),
            );
        }
        if kernel {
            let pdev = kernel::container_of!(dev, b::platform_device, dev);
            let irq = b::platform_get_irq(pdev, 0);
            if irq < 0 {
                return irq;
            }
            let rc = kmi::irq::devm_request_irq(
                dev,
                irq as u32,
                Some(bark),
                0,
                c"mt_wdt".as_ptr(),
                s.cast(),
            );
            if rc != 0 {
                return rc;
            }
        }
        let rc = b::__devm_add_action(dev, Some(quiesce), s.cast(), c"mtk_wdk".as_ptr());
        if rc != 0 {
            return rc;
        }
        status(resume_owner(s))
    }
}

pub(super) unsafe fn start(s: *mut State, sec: u32) -> HwResult {
    unsafe {
        locked(s, |o, hw| {
            hw.start(sec)?;
            o.user = true;
            Ok(())
        })?;
        drain(s);
        Ok(())
    }
}

pub(super) unsafe fn stop(s: *mut State) -> HwResult {
    unsafe {
        locked(s, |o, hw| {
            hw.stop()?;
            o.user = false;
            o.round = Kicker::default();
            if o.feeding() {
                hw.start_kicker()?;
                schedule(s);
            }
            Ok(())
        })
    }
}

pub(super) unsafe fn ping(s: *mut State) -> HwResult {
    unsafe { locked(s, |_, hw| hw.ping()) }
}

pub(super) unsafe fn set_timeout(s: *mut State, sec: u32) -> HwResult {
    unsafe { locked(s, |_, hw| hw.set_timeout(sec)) }
}

unsafe extern "C" fn suspend(dev: *mut b::device) -> i32 {
    unsafe {
        let s = p::dev_get_drvdata(dev).cast::<State>();
        let result = locked(s, |o, hw| {
            hw.stop()?;
            o.paused = true;
            Ok(())
        });
        if result.is_ok() {
            drain(s);
        }
        status(result)
    }
}

unsafe extern "C" fn resume(dev: *mut b::device) -> i32 {
    unsafe { status(resume_owner(p::dev_get_drvdata(dev).cast())) }
}

pub(super) unsafe extern "C" fn shutdown(pdev: *mut b::platform_device) {
    unsafe { quiesce(p::dev_get_drvdata(&raw mut (*pdev).dev)) };
}

pub(super) static PM: b::dev_pm_ops = b::dev_pm_ops {
    suspend: Some(suspend),
    resume: Some(resume),
    freeze: Some(suspend),
    thaw: Some(resume),
    poweroff: Some(suspend),
    restore: Some(resume),
    ..unsafe { mem::zeroed() }
};
