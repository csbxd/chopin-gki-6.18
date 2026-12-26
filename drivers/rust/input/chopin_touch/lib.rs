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
// panel field under LOCK. TRANSITION orders display notifications across
// cancel_work_sync, which cannot run while holding the worker's I/O mutex.
#[repr(C)]
struct State {
    panel: Panel,
    resume_work: b::work_struct,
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
    blank_pending: bool,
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
    unsafe fn sleep(&mut self) {
        self.blank_pending = false;
        unsafe {
            if self.display.palm_enabled() {
                if let Err(e) = self.chip.set_palm(&mut self.bus, false) {
                    pr_warn!("touch palm disable failed ({})\n", e.to_errno());
                }
            }
            if self.modes[14] != 0
                && self.chip.sleep(&mut self.bus, true).is_ok()
                && irq::enable_irq_wake((*self.bus.spi).irq as u32) == 0
            {
                self.display.mode = touch::PanelMode::GestureWake;
                self.mask(false);
            } else {
                self.mask(true);
                if let Err(e) = self.chip.sleep(&mut self.bus, false) {
                    pr_warn!("touch sleep failed ({})\n", e.to_errno());
                }
            }
        }
    }
}

unsafe extern "C" fn resume_worker(work: *mut b::work_struct) {
    unsafe {
        let st = kernel::container_of!(work, State, resume_work);
        LOCK.with(|| {
            let p = &mut (*st).panel;
            if !p.display.needs_reload() {
                return;
            }
            p.mask(true);
            if p.display.mode == touch::PanelMode::GestureWake {
                let _ = irq::disable_irq_wake((*p.bus.spi).irq as u32);
            }
            p.display.mode = touch::PanelMode::DeepSleep;
            p.blank_pending = false;
            p.ready = false;
            for attempt in 0..3 {
                if attempt != 0 {
                    b::msleep(20)
                }
                match fw::load(p) {
                    Ok(()) => {
                        p.ready = true;
                        break;
                    }
                    Err(rc) => pr_warn!("NT36672C reload failed ({})\n", rc),
                }
            }
            p.display.resumed(p.ready);
            if p.ready {
                for (mode, &value) in p.modes.iter().enumerate() {
                    if value != 0 && mode != 14 {
                        if let Err(e) = p.chip.set_mode(&mut p.bus, mode, value) {
                            pr_warn!("touch mode restore failed ({})\n", e.to_errno());
                        }
                    }
                }
                if p.display.palm_enabled() {
                    if let Err(e) = p.chip.set_palm(&mut p.bus, true) {
                        pr_warn!("touch palm restore failed ({})\n", e.to_errno());
                    }
                }
                p.mask(false);
            }
        });
    }
}

// Caller holds LOCK. Panel wake may need to make progress before the
// freezable queues thaw. The worker rechecks parent PM state before SPI.
unsafe fn queue_resume(st: *mut State) {
    unsafe {
        let _ = UnfreezableWork::queue(&raw mut (*st).resume_work);
    }
}

unsafe extern "C" fn bus_display(on: bool) {
    // Bus unregister waits for all service readers.
    unsafe {
        TRANSITION.with(|| {
            let st = STATE.ptr().read();
            if st.is_null() {
                return;
            }
            if !on {
                b::cancel_work_sync(&raw mut (*st).resume_work);
            }
            LOCK.with(|| {
                let p = &mut (*st).panel;
                let changed = p.display.on != on;
                match p.display.display(on) {
                    touch::Transition::Reload => queue_resume(st),
                    touch::Transition::Blank => {
                        frame::release(p);
                        if p.display.clear_palm() {
                            sysfs::DEVICE.notify(c"palm_sensor");
                        }
                        if p.display.pm_suspended {
                            p.blank_pending = true
                        } else {
                            p.sleep()
                        }
                    }
                    touch::Transition::Idle => (),
                }
                if changed {
                    sysfs::DEVICE.notify(c"suspend_state");
                }
            });
        });
    }
}

unsafe extern "C" fn irq_thread(_: i32, data: *mut c_void) -> b::irqreturn {
    unsafe {
        LOCK.with(|| {
            let p = &mut (*data.cast::<State>()).panel;
            if !p.ready {
                return;
            }
            if p.display.accept_irq() {
                frame::report(p)
            } else if p.display.pm_suspended {
                p.mask(true)
            }
        });
    }
    b::irqreturn::IRQ_HANDLED
}

unsafe extern "C" fn suspend(dev: *mut b::device) -> i32 {
    // Leave the wake source armed. An arriving edge is latched and masked
    // by irq_thread without touching the sleeping parent controller.
    unsafe {
        let st = b::dev_get_drvdata(dev).cast::<State>();
        LOCK.with(|| (*st).panel.display.pm_suspended = true);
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
                if core::mem::take(&mut p.display.pending_irq) && p.ready && p.display.accept_irq()
                {
                    frame::report(p);
                    p.mask(false);
                }
                if p.display.needs_reload() {
                    queue_resume(st)
                } else if p.blank_pending {
                    p.sleep()
                }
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
        p.bus.spi = spi_dev;
        p.input = input_dev;
        p.chip = touch::Controller::default();
        p.display.on = true;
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
        LOCK.with(|| (*st).panel.ready = true);
        let rc = MISC.register(dev);
        (*st).misc_registered = rc == 0;
        if rc != 0 {
            pr_warn!("touch misc registration failed ({})\n", rc);
        }
        let rc = chopin_bus::chopin_bus_touch_register_ops(&BUS_OPS);
        (*st).bus_registered = rc == 0;
        if rc != 0 {
            pr_warn!("touch bus registration failed ({})\n", rc);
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
        b::cancel_work_sync(&raw mut (*st).resume_work);
        // Drain IRQ notifications under LOCK before unregistering the class.
        LOCK.with(|| {
            STATE.ptr().write(ptr::null_mut());
            (*st).panel.ready = false;
        });
        sysfs::DEVICE.unregister();
        if (*st).misc_registered {
            MISC.unregister();
        }
        LOCK.with(|| {
            let p = &mut (*st).panel;
            if p.display.mode == touch::PanelMode::GestureWake {
                let _ = irq::disable_irq_wake((*spi_dev).irq as u32);
            }
            p.mask(false);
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
