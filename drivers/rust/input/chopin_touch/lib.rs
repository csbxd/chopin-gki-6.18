// SPDX-License-Identifier: GPL-2.0-only
//! Linux SPI, input, display, power and Xiaomi touch callbacks.
#![deny(unsafe_op_in_unsafe_fn)]
#[path = "../../core/chopin_bus/api.rs"]
mod chopin_bus;
mod frame;
mod fw;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
mod spi_ops;
mod sysfs;
#[path = "../../hw/src/touch.rs"]
pub mod touch;

use core::{
    ffi::{c_char, c_void},
    ptr,
};
use kernel::{bindings as b, prelude::*};
use kmi::{
    input, irq, misc,
    spi::{self, spi_device, spi_driver},
    sync::{Mutex, Storage},
    work::UnfreezableWork,
};

const TRACE_TOUCH_BOOT: bool = kmi::profile::LAB;

struct ChopinTouch;

module! {
    type: ChopinTouch,
    name: "chopin_touch",
    authors: ["Chopin"],
    description: "Novatek NT36672C SPI touchscreen",
    license: "GPL",
    alias: [
        "of:N*T*Cnovatek,NVT-ts-spi",
        "of:N*T*Cnovatek,NVT-ts-spiC*",
        "of:N*T*Cxiaomi,chopin-nt36672c",
        "of:N*T*Cxiaomi,chopin-nt36672cC*",
    ],
}

const ENOMEM: i32 = -(b::ENOMEM as i32);
const ENODEV: i32 = -(b::ENODEV as i32);
const EINVAL: isize = -(b::EINVAL as isize);
const EFAULT: isize = -(b::EFAULT as isize);
const ENOTTY: isize = -(b::ENOTTY as isize);
const ABS_MT_POSITION_X: u32 = 0x35;
const ABS_MT_POSITION_Y: u32 = 0x36;
const ABS_MT_TOUCH_MAJOR: u32 = 0x30;
const ABS_MT_PRESSURE: u32 = 0x3a;
const MT_TOOL_FINGER: u32 = 0;
const KEY_WAKEUP: u32 = 143;

const XMT_MAGIC: u32 = b'T' as u32;
const STOCK_MAGIC: u32 = b't' as u32;

// The workqueue touches resume_work concurrently. Only borrow the disjoint
// panel field under LOCK. TRANSITION orders display events, PM and worker
// transitions. Never drain IRQ or work while holding the handler's mutex.
#[repr(C)]
struct State {
    panel: Panel,
    resume_work: b::work_struct,
    stale: b::delayed_work,
    heartbeat: b::delayed_work,
    misc_registered: bool,
    bus_registered: bool,
}
#[repr(C)]
struct Panel {
    bus: spi_ops::Bus,
    input: *mut input::input_dev,
    chip: touch::Controller,
    display: touch::Display,
    fw_buf: *mut u8,
    fw_size: usize,
    modes: [i32; 20],
    irq_disabled: bool,
    wake_armed: bool,
    stale_at: u64,
    next_log: u64,
    ready: bool,
}
static LOCK: Mutex = Mutex::new();
static TRANSITION: Mutex = Mutex::new();
static STATE: Storage<*mut State> = Storage::zeroed();
static DRIVER: Storage<spi_driver> = Storage::zeroed();
static MISC: misc::Misc = misc::Misc::new();
static BUS_OPS: chopin_bus::Touch = chopin_bus::Touch {
    gesture_enabled: Some(bus_gesture),
    doubleclick_enabled: Some(bus_double),
    display_notify: Some(bus_display),
    retention: Some(retention),
};
static MATCHES: kmi::platform::Matches<3> =
    kmi::platform::Matches::new([c"novatek,NVT-ts-spi", c"xiaomi,chopin-nt36672c", c""]);

const fn spi_id(name: &[u8]) -> b::spi_device_id {
    let mut id = b::spi_device_id {
        name: [0; 32],
        driver_data: 0,
    };
    let mut i = 0;
    while i < name.len() {
        id.name[i] = name[i] as c_char;
        i += 1;
    }
    id
}

static ID_TABLE: [b::spi_device_id; 3] = [
    spi_id(b"NVT-ts-spi"),
    spi_id(b"chopin-nt36672c"),
    spi_id(b""),
];

unsafe extern "C" fn bus_gesture() -> bool {
    unsafe {
        LOCK.with(|| {
            let st = STATE.ptr().read();
            !st.is_null() && (*st).panel.display.mode == touch::PanelMode::GestureWake
        })
    }
}

unsafe extern "C" fn bus_double() -> bool {
    unsafe {
        LOCK.with(|| {
            let st = STATE.ptr().read();
            !st.is_null() && (*st).panel.modes[14] != 0
        })
    }
}

impl Panel {
    // SAFETY: bound SPI endpoint, LOCK held. Keep a single balanced mask
    // across deep sleep, deferred IRQs and unsuccessful reloads.
    unsafe fn mask(&mut self, disabled: bool) {
        if self.irq_disabled == disabled {
            return;
        }
        unsafe {
            let n = (*self.bus.spi).irq as u32;
            if disabled {
                irq::disable_irq_nosync(n)
            } else {
                irq::enable_irq(n)
            }
        }
        self.irq_disabled = disabled;
    }
    fn may_wake(&self) -> bool {
        // Equivalent to device_may_wakeup for this wake-capable SPI device.
        unsafe {
            self.modes[14] != 0
                && !ptr::read_volatile(&raw const (*self.bus.spi).dev.power.wakeup).is_null()
        }
    }

    unsafe fn disarm(&mut self) -> bool {
        if self.wake_armed {
            if unsafe { irq::disable_irq_wake((*self.bus.spi).irq as u32) } != 0 {
                return false;
            }
            self.wake_armed = false;
        }
        true
    }

    unsafe fn release(&mut self) {
        unsafe {
            frame::release(self);
        }
        self.display.slots = touch::Slots::default();
        self.stale_at = 0;
        if self.display.clear_palm() {
            unsafe {
                sysfs::DEVICE.notify(c"palm_sensor");
            }
        }
    }

    unsafe fn quarantine(&mut self) {
        unsafe {
            self.mask(true);
            self.disarm();
        }
        self.ready = false;
        self.display.mode = touch::PanelMode::DeepSleep;
        // Only a subsequent ON may retry. In particular, read_frame()
        // immediately asks the worker whether it should queue another load.
        self.display.verify_pending = false;
        self.display.recovery = touch::Recovery::Quarantine;
        self.display.pending_irq = false;
    }

    // TRANSITION and LOCK held, threaded handler drained. No PM or power
    // notification can overtake the command, readback or settle interval.
    unsafe fn sleep(&mut self) {
        unsafe {
            self.display.mode = touch::PanelMode::DeepSleep;
            let mut ok = self.disarm();
            if self.display.palm_enabled() {
                ok &= self.chip.set_palm(&mut self.bus, false).is_ok();
                b::msleep(35);
            }
            if ok && self.may_wake() {
                let n = (*self.bus.spi).irq as u32;
                let armed = &mut self.wake_armed;
                if self
                    .chip
                    .gesture(&mut self.bus, || {
                        let rc = irq::enable_irq_wake(n);
                        if rc != 0 {
                            return Err(hw_traits::HwError::Errno(rc));
                        }
                        *armed = true;
                        Ok(())
                    })
                    .is_ok()
                    && self.may_wake()
                {
                    self.display.guard.entered(now_ms());
                    self.display.mode = touch::PanelMode::GestureWake;
                    self.display.verified();
                    self.ready = true;
                    self.mask(false);
                    return;
                }
            }
            self.quarantine();
            let _ = self.chip.sleep(&mut self.bus, false);
        }
    }

    unsafe fn restore(&mut self) -> hw_traits::HwResult {
        for (mode, &value) in self.modes.iter().enumerate() {
            if value != 0 && mode != 14 {
                self.chip.set_mode(&mut self.bus, mode, value)?;
                unsafe {
                    b::msleep(10);
                }
            }
        }
        if self.display.palm_enabled() {
            self.chip.set_palm(&mut self.bus, true)?;
            unsafe {
                b::msleep(35);
            }
        }
        self.chip.event(&mut self.bus)
    }
}

fn now_ms() -> u64 {
    unsafe { b::ktime_get_mono_fast_ns() / 1_000_000 }
}

// TRANSITION serializes PM, DRM and recovery. Never wait for an IRQ with
// LOCK held. An already queued worker rechecks the latest generation.
unsafe fn drain_irq(st: *mut State) {
    unsafe {
        let n = LOCK.with(|| {
            let p = &mut (*st).panel;
            p.ready = false;
            p.mask(true);
            p.disarm();
            (*p.bus.spi).irq as u32
        });
        irq::synchronize(n);
    }
}

unsafe extern "C" fn resume_worker(work: *mut b::work_struct) {
    unsafe {
        let st = kernel::container_of!(work, State, resume_work);
        TRANSITION.with(|| {
            let generation = LOCK.with(|| {
                let p = &mut (*st).panel;
                if !p.display.needs_reload() {
                    return None;
                }
                if p.display.can_verify(p.ready, p.irq_disabled)
                    && p.chip.verify(&mut p.bus).is_ok()
                {
                    p.display.verified();
                    return None;
                }
                if p.display.mode == touch::PanelMode::Active {
                    p.release();
                    if !p.display.guard.allow_active_reload(now_ms()) {
                        p.quarantine();
                        return None;
                    }
                }
                p.ready = false;
                Some(p.display.generation)
            });
            let Some(generation) = generation else { return };
            drain_irq(st);
            LOCK.with(|| {
                let p = &mut (*st).panel;
                if generation != p.display.generation || !p.display.needs_reload() {
                    return;
                }
                p.display.pending_irq = false;
                let awake = p.display.on;
                if p.wake_armed || (!awake && !p.may_wake()) {
                    p.quarantine();
                    return;
                }
                p.display.mode = touch::PanelMode::DeepSleep;
                if let Err(rc) = fw::load(p) {
                    pr_warn!("NT36672C recovery failed ({})\n", rc);
                    p.quarantine();
                    return;
                }
                if !awake {
                    p.sleep();
                } else if p.restore().is_ok() {
                    p.display.resumed(true);
                    p.ready = true;
                    p.mask(false);
                } else {
                    p.quarantine();
                }
            });
        });
    }
}

// Caller holds LOCK. The same predicate is checked when the worker starts.
unsafe fn queue_resume(st: *mut State) {
    unsafe {
        if (*st).panel.display.needs_reload() {
            UnfreezableWork::queue(&raw mut (*st).resume_work);
        }
    }
}

unsafe extern "C" fn bus_display(on: bool, generation: u64, replay: bool) {
    unsafe {
        TRANSITION.with(|| {
            let st = STATE.ptr().read();
            if st.is_null() {
                return;
            }
            let blank = LOCK.with(|| {
                let p = &mut (*st).panel;
                if p.display.stopping {
                    return false;
                }
                let changed = p.display.on != on;
                p.display.generation = generation;
                let action = p.display.display(on);
                if changed {
                    sysfs::DEVICE.notify(c"suspend_state");
                }
                match action {
                    touch::Transition::Blank => {
                        let powered =
                            p.ready && !p.irq_disabled && !replay && !p.display.pm_suspended;
                        p.ready = false;
                        p.mask(true);
                        if !powered {
                            p.release();
                            p.quarantine();
                        }
                        powered
                    }
                    touch::Transition::Reload => {
                        queue_resume(st);
                        false
                    }
                    touch::Transition::Idle => false,
                }
            });
            if blank {
                drain_irq(st);
                LOCK.with(|| {
                    let p = &mut (*st).panel;
                    p.release();
                    if p.display.can_blank(generation) {
                        p.sleep();
                    }
                });
            }
        });
    }
}

unsafe extern "C" fn retention(retained: bool) {
    unsafe {
        TRANSITION.with(|| {
            let st = STATE.ptr().read();
            if st.is_null() {
                return;
            }
            LOCK.with(|| {
                let p = &mut (*st).panel;
                p.display.retained = retained && !p.display.on;
                if !retained && !p.display.on {
                    p.quarantine();
                } else if retained {
                    queue_resume(st);
                }
            });
        });
    }
}

unsafe extern "C" fn stale_worker(_: *mut b::work_struct) {
    unsafe {
        LOCK.with(|| {
            let st = STATE.ptr().read();
            if st.is_null() {
                return;
            }
            let p = &mut (*st).panel;
            if p.ready && p.stale_at != 0 && p.display.mode == touch::PanelMode::Active {
                let left = p.stale_at.saturating_sub(now_ms());
                if left == 0 {
                    p.release();
                } else {
                    kmi::work::mod_freezable_delayed_work(
                        &raw mut (*st).stale,
                        b::__msecs_to_jiffies(left as u32),
                    );
                }
            }
        });
    }
}

// Only the worker may perform SPI recovery. This delayed callback just
// checks the current panel state under LOCK and queues the existing worker.
unsafe extern "C" fn heartbeat_worker(_: *mut b::work_struct) {
    unsafe {
        LOCK.with(|| {
            let st = STATE.ptr().read();
            if st.is_null() {
                return;
            }
            let p = &mut (*st).panel;
            if !p.ready || p.irq_disabled {
                return;
            }
            if let Some(left) = p.display.check_heartbeat(now_ms()) {
                kmi::work::queue_freezable_delayed_work(
                    &raw mut (*st).heartbeat,
                    b::__msecs_to_jiffies(left),
                );
            } else if p.display.recovery == touch::Recovery::Silent {
                p.mask(true);
                queue_resume(st);
            }
        });
    }
}

unsafe fn read_frame(st: *mut State) {
    unsafe {
        let p = &mut (*st).panel;
        frame::report(p);
        if p.display.guard.heartbeat_deadline != 0 && p.display.mode == touch::PanelMode::Active {
            kmi::work::queue_freezable_delayed_work(
                &raw mut (*st).heartbeat,
                b::__msecs_to_jiffies(1501),
            );
        }
        if p.stale_at != 0 {
            kmi::work::queue_freezable_delayed_work(
                &raw mut (*st).stale,
                b::__msecs_to_jiffies(250),
            );
        }
        queue_resume(st);
    }
}

unsafe extern "C" fn irq_thread(_: i32, data: *mut c_void) -> b::irqreturn {
    unsafe {
        LOCK.with(|| {
            let st = data.cast::<State>();
            let p = &mut (*st).panel;
            if !p.ready || p.irq_disabled {
                return;
            }
            if p.display.accept_irq() {
                read_frame(st);
            } else if p.display.pm_suspended {
                p.mask(true);
            }
        });
    }
    b::irqreturn::IRQ_HANDLED
}

unsafe extern "C" fn suspend(dev: *mut b::device) -> i32 {
    unsafe {
        let st = b::dev_get_drvdata(dev).cast::<State>();
        TRANSITION.with(|| {
            LOCK.with(|| {
                let p = &mut (*st).panel;
                if p.wake_armed && !p.may_wake() {
                    p.quarantine();
                }
                p.display.guard.heartbeat_deadline = 0;
                p.display.pm_suspended = true;
            })
        });
    }
    0
}

unsafe extern "C" fn resume(dev: *mut b::device) -> i32 {
    unsafe {
        let st = b::dev_get_drvdata(dev).cast::<State>();
        TRANSITION.with(|| {
            LOCK.with(|| {
                let p = &mut (*st).panel;
                p.display.pm_suspended = false;
                if core::mem::take(&mut p.display.pending_irq)
                    && p.ready
                    && !p.display.needs_reload()
                    && p.display.accept_irq()
                {
                    read_frame(st);
                    let p = &mut (*st).panel;
                    if p.ready
                        && !matches!(
                            p.display.recovery,
                            touch::Recovery::Watchdog
                                | touch::Recovery::Storm
                                | touch::Recovery::Quarantine
                        )
                    {
                        p.mask(false);
                    }
                }
                queue_resume(st);
            })
        });
    }
    0
}

static PM: b::dev_pm_ops = b::dev_pm_ops {
    suspend: Some(suspend),
    resume: Some(resume),
    ..unsafe { core::mem::zeroed() }
};

unsafe extern "C" fn ioctl(_: *mut b::file, cmd: u32, arg: usize) -> isize {
    let magic = (cmd >> 8) & 255;
    if magic != XMT_MAGIC && magic != STOCK_MAGIC {
        return ENOTTY;
    }
    let stock = magic == STOCK_MAGIC;
    let mut v = [0i32; 4];
    let nr = cmd & 255;
    // Stock SET_LONG_VALUE carries a word count followed by a payload.
    // NT36672C has no setModeLongValue callback. Never send the count to SPI.
    if stock && nr == 7 {
        return -(b::EOPNOTSUPP as isize);
    }
    unsafe {
        if b::copy_from_user(
            v.as_mut_ptr().cast(),
            arg as *const c_void,
            if stock { 12 } else { 8 },
        ) != 0
        {
            return EFAULT;
        }
        let (mode, value) = if stock {
            if v[0] != 0 {
                return EINVAL;
            }
            // Stock mode 11 is AOD, 12 is RF. Legacy mode 11 is RF.
            (
                match v[1] {
                    11 => return -(b::EOPNOTSUPP as isize),
                    12 => 11,
                    m => m,
                },
                v[2],
            )
        } else {
            (v[0], v[1])
        };
        if !(0..20).contains(&mode) {
            return EINVAL;
        }
        let def = if mode == 7 { 2 } else { 0 };
        let max = match mode {
            2 | 3 => 2,
            7 | 8 => 3,
            9 => 240,
            _ => 1,
        };
        let bytes = LOCK.with(|| {
            let st = STATE.ptr().read();
            if st.is_null() {
                return ENODEV as isize;
            }
            let p = &mut (*st).panel;
            let Some(slot) = p.modes.get_mut(mode as usize) else {
                return EINVAL;
            };
            match nr {
                0 | 6 | 7 => {
                    let value = if nr == 6 { def } else { value };
                    if mode != 14 && touch::command(mode as usize, value).is_none() {
                        return -(b::EOPNOTSUPP as isize);
                    }
                    if !(0..=max).contains(&value) || (mode == 14 && nr == 7) {
                        return EINVAL;
                    }
                    // DT2W is applied on blank. Hardware modes can be deferred
                    // across a reload, but never commit a failed SPI request.
                    if mode != 14 && p.display.mode == touch::PanelMode::Active {
                        if !p.ready || p.display.pm_suspended {
                            return -(b::EAGAIN as isize);
                        }
                        if let Err(e) = p.chip.set_mode(&mut p.bus, mode as usize, value) {
                            return e.to_errno() as isize;
                        }
                    }
                    *slot = value;
                    v[0] = 0;
                    if stock {
                        4
                    } else {
                        0
                    }
                }
                1..=4 => {
                    v[0] = match nr {
                        1 => *slot,
                        2 => def,
                        3 => 0,
                        _ => max,
                    };
                    4
                }
                5 => {
                    v = [*slot, def, 0, max];
                    16
                }
                _ => ENOTTY,
            }
        });
        if bytes <= 0 {
            return bytes;
        }
        if b::copy_to_user(arg as *mut c_void, v.as_ptr().cast(), bytes as usize) != 0 {
            return EFAULT;
        }
    }
    0
}

fn probe_error(step: &str, rc: i32) -> i32 {
    pr_err!("NT36672C {} failed ({})\n", step, rc);
    rc
}

unsafe extern "C" fn probe(spi_dev: *mut spi_device) -> i32 {
    unsafe {
        let dev = &raw mut (*spi_dev).dev;
        let input_dev = input::devm_input_allocate_device(dev);
        if input_dev.is_null() {
            return probe_error("devm_input_allocate_device", ENOMEM);
        }
        (*input_dev).name = c"NVTCapacitiveTouchScreen".as_ptr();
        (*input_dev).id.bustype = 0x1c; // BUS_SPI
        input::input_set_capability(input_dev, input::EV_KEY, KEY_WAKEUP);
        input::input_set_abs_params(input_dev, ABS_MT_POSITION_X, 0, 1079, 0, 0);
        input::input_set_abs_params(input_dev, ABS_MT_POSITION_Y, 0, 2399, 0, 0);
        input::input_set_abs_params(input_dev, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
        input::input_set_abs_params(input_dev, ABS_MT_PRESSURE, 0, 1000, 0, 0);
        input::input_set_capability(input_dev, input::EV_KEY, frame::BTN_TOUCH);
        // INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED
        let rc = input::input_mt_init_slots(input_dev, touch::SLOTS as u32, 0x02 | 0x04);
        if rc != 0 {
            return probe_error("input_mt_init_slots", rc);
        }
        let st = platform_alloc(dev);
        if st.is_null() {
            return probe_error("platform_alloc", ENOMEM);
        }

        let p = &mut (*st).panel;
        p.bus.init(spi_dev);
        p.input = input_dev;
        p.chip = touch::Controller::default();
        p.display.on = true;
        kmi::work::init_delayed_work(&raw mut (*st).stale, stale_worker);
        kmi::work::init_delayed_work(&raw mut (*st).heartbeat, heartbeat_worker);
        b::init_work_with_key(
            &raw mut (*st).resume_work,
            Some(resume_worker),
            false,
            c"chopin_touch_resume".as_ptr(),
            ptr::null_mut(),
        );

        if let Err(e) = p.chip.identify(&mut p.bus) {
            return probe_error("identify", e.to_errno());
        }
        if let Err(rc) = fw::load(p) {
            return probe_error("firmware", rc);
        }
        let rc = input::input_register_device(input_dev);
        if rc != 0 {
            return probe_error("input_register_device", rc);
        }
        let irqno = (*spi_dev).irq;
        if irqno <= 0 {
            return probe_error("SPI IRQ lookup", if irqno < 0 { irqno } else { ENODEV });
        }
        let rc = irq::devm_request_threaded_irq(
            dev,
            irqno as u32,
            None,
            Some(irq_thread),
            (b::IRQF_ONESHOT as usize) | 0x01, // IRQF_TRIGGER_RISING
            c"chopin-touch".as_ptr(),
            st.cast(),
        );
        if rc != 0 {
            return probe_error("devm_request_threaded_irq", rc);
        }

        spi::spi_set_drvdata(spi_dev, st.cast());
        if !LOCK.with(|| {
            if !STATE.ptr().read().is_null() {
                return false;
            }
            STATE.ptr().write(st);
            true
        }) {
            return -(b::EBUSY as i32);
        }
        if let Err(rc) = sysfs::register(dev) {
            LOCK.with(|| STATE.ptr().write(ptr::null_mut()));
            return probe_error("touch class", rc);
        }
        b::device_set_wakeup_capable(dev, true);
        let rc = b::device_set_wakeup_enable(dev, true);
        if rc != 0 {
            b::device_set_wakeup_capable(dev, false);
            LOCK.with(|| STATE.ptr().write(ptr::null_mut()));
            sysfs::DEVICE.unregister();
            return probe_error("wakeup", rc);
        }
        LOCK.with(|| (*st).panel.ready = true);
        let rc = MISC.register(dev);
        (*st).misc_registered = rc == 0;
        if rc != 0 {
            pr_warn!("touch misc registration failed ({})\n", rc);
        }
        let rc = chopin_bus::chopin_bus_touch_register_ops(&BUS_OPS);
        (*st).bus_registered = rc == 0;
        if rc != 0 {
            remove(spi_dev);
            return probe_error("touch bus", rc);
        }
        0
    }
}

unsafe fn platform_alloc(dev: *mut b::device) -> *mut State {
    unsafe { kmi::platform::devm_kzalloc(dev, core::mem::size_of::<State>(), b::GFP_KERNEL).cast() }
}

unsafe extern "C" fn remove(spi_dev: *mut spi_device) {
    unsafe {
        let st = spi::spi_get_drvdata(spi_dev).cast::<State>();
        if (*st).bus_registered {
            chopin_bus::chopin_bus_touch_unregister_ops(&BUS_OPS);
        }
        TRANSITION.with(|| {
            LOCK.with(|| {
                STATE.ptr().write(ptr::null_mut());
                (*st).panel.display.stopping = true;
                (*st).panel.ready = false;
            });
            drain_irq(st);
        });
        kmi::work::cancel_delayed_work_sync(&raw mut (*st).heartbeat);
        b::cancel_work_sync(&raw mut (*st).resume_work);
        kmi::work::cancel_delayed_work_sync(&raw mut (*st).stale);
        sysfs::DEVICE.unregister();
        if (*st).misc_registered {
            MISC.unregister();
        }
        let dev = &raw mut (*spi_dev).dev;
        b::device_set_wakeup_enable(dev, false);
        b::device_set_wakeup_capable(dev, false);
        LOCK.with(|| {
            (*st).panel.disarm();
            (*st).panel.mask(false);
        });
    }
}

impl kernel::Module for ChopinTouch {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LOCK.init(c"chopin_touch");
            TRANSITION.init(c"chopin_display");
            MISC.init(owner.as_ptr(), c"xiaomi-touch", ioctl);
            let driver = DRIVER.ptr();
            (*driver).probe = Some(probe);
            (*driver).remove = Some(remove);
            (*driver).driver.pm = &PM;
            (*driver).id_table = ID_TABLE.as_ptr();
            (*driver).driver.name = c"chopin_touch".as_ptr();
            (*driver).driver.of_match_table = MATCHES.as_ptr();
            kernel::error::to_result(spi::__spi_register_driver(owner.as_ptr(), driver))?;
        }
        Ok(Self)
    }
}

impl Drop for ChopinTouch {
    fn drop(&mut self) {
        unsafe { spi::spi_unregister_driver(DRIVER.ptr()) }
    }
}
