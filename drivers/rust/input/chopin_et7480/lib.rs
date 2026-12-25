// SPDX-License-Identifier: GPL-2.0-only
//! ET7480 USB-C analog audio switch, based on stock 4.14 register programming.
#![deny(unsafe_op_in_unsafe_fn)]

mod api;
#[path = "../../hw/src/et7480.rs"]
pub mod et7480;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;

use core::{
    ffi::c_void,
    ptr,
    sync::atomic::{AtomicBool, Ordering},
};
use kernel::{bindings as b, error, prelude::*};
use kmi::{
    i2c::{self, i2c_client, i2c_driver},
    notifier::Blocking,
    platform as p,
    power_supply::{self, power_supply_propval},
    sync::{Mutex, Storage},
    work::FreezableWork,
};

module! {
    type: ChopinEt7480,
    name: "chopin_et7480",
    authors: ["Chopin"],
    description: "ET7480 Type-C audio switch",
    license: "GPL",
    alias: [
        "of:N*T*Cmediatek,et7480-audioswitch",
        "of:N*T*Cmediatek,et7480-driver",
        "of:N*T*Cxiaomi,chopin-et7480",
    ],
}

use core::ffi::c_char;
use hw_traits::{Delay, HwError, HwResult, I2cBus};
struct ChopinEt7480;
// Keep the legacy lookup signature checked without importing the inline C helper.
const _: unsafe extern "C" fn(*mut b::device_node) -> *mut i2c_client =
    api::of_find_i2c_device_by_node;
struct Bus(*mut i2c_client);
impl I2cBus for Bus {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        unsafe {
            if (*self.0).addr != addr {
                return Err(HwError::NoDev);
            }
            match (tx, rx) {
                ([r], [v]) => {
                    let rc = i2c::i2c_smbus_read_byte_data(self.0, *r);
                    if rc < 0 {
                        return Err(HwError::Errno(rc));
                    }
                    *v = rc as u8;
                }
                ([r, v], []) => {
                    let rc = i2c::i2c_smbus_write_byte_data(self.0, *r, *v);
                    if rc < 0 {
                        return Err(HwError::Errno(rc));
                    }
                }
                _ => return Err(HwError::Invalid),
            }
            Ok(())
        }
    }
}
struct Sleep;
impl Delay for Sleep {
    fn delay_us(&mut self, us: u32) {
        unsafe {
            b::usleep_range_state(
                us as usize,
                us as usize + if us == 50 { 10 } else { 500 },
                b::TASK_UNINTERRUPTIBLE,
            )
        }
    }
}
#[allow(improper_ctypes)]
unsafe extern "C" {
    fn devm_pinctrl_get(dev: *mut b::device) -> *mut c_void;
    fn pinctrl_lookup_state(p: *mut c_void, name: *const c_char) -> *mut c_void;
    fn pinctrl_select_state(p: *mut c_void, state: *mut c_void) -> i32;
}
struct State {
    bus: Bus,
    switch: et7480::Switch,
    pins: *mut c_void,
    uart_on: *mut c_void,
    uart_off: *mut c_void,
}
static APPLY: Storage<FreezableWork> = Storage::zeroed();
static DETECT: Storage<FreezableWork> = Storage::zeroed();
static LOCK: Mutex = Mutex::new();
static STATE: Storage<*mut State> = Storage::zeroed();
static DRIVER: Storage<i2c_driver> = Storage::zeroed();
static CHAIN: Blocking = Blocking::new();
static PSY_NB: Storage<b::notifier_block> = Storage::zeroed();
static PENDING_AUDIO: AtomicBool = AtomicBool::new(false);
static MATCHES: p::Matches<4> = p::Matches::new([
    c"mediatek,et7480-audioswitch",
    c"mediatek,et7480-driver",
    c"xiaomi,chopin-et7480",
    c"",
]);

fn status(rc: HwResult<i32>) -> i32 {
    rc.unwrap_or_else(|e| e.to_errno())
}
fn with_state(f: impl FnOnce(&mut State) -> i32) -> i32 {
    unsafe { LOCK.with(|| STATE.ptr().read().as_mut().map_or(-(b::ENODEV as i32), f)) }
}
impl State {
    fn dev(&self) -> *mut c_void {
        unsafe { (&raw mut (*self.bus.0).dev).cast() }
    }
    fn apply(&mut self, audio: bool) -> i32 {
        let dev = self.dev();
        unsafe {
            FreezableWork::cancel(DETECT.ptr());
        }
        if audio && !self.pins.is_null() {
            let rc = unsafe { pinctrl_select_state(self.pins, self.uart_off) };
            if rc != 0 {
                return rc;
            }
        }
        let result = self
            .switch
            .apply(&mut self.bus, &mut Sleep, audio, |on| unsafe {
                CHAIN.notify(usize::from(on), dev);
            });
        if let Err(e) = result {
            if audio {
                self.apply(false);
            }
            return e.to_errno();
        }
        if let Some(ms) = self.switch.detect_ms() {
            unsafe { FreezableWork::schedule(DETECT.ptr(), b::__msecs_to_jiffies(ms)) };
            0
        } else if !self.pins.is_null() {
            unsafe { pinctrl_select_state(self.pins, self.uart_on) }
        } else {
            0
        }
    }
}
unsafe extern "C" fn detect(_: *mut b::work_struct) {
    with_state(|s| {
        let dev = s.dev();
        if s.switch
            .detect(&mut s.bus, &mut Sleep, |on| unsafe {
                CHAIN.notify(usize::from(on), dev);
            })
            .is_err()
        {
            return s.apply(false);
        }
        0
    });
}
unsafe extern "C" fn audio_work(_: *mut b::work_struct) {
    with_state(|s| {
        let audio = PENDING_AUDIO.load(Ordering::Acquire);
        if audio && s.switch.detect_ms().is_some() {
            return 0;
        }
        s.apply(audio)
    });
}
unsafe extern "C" fn psy_notify(_: *mut b::notifier_block, event: usize, data: *mut c_void) -> i32 {
    unsafe {
        if event != 0 || data.is_null() {
            return b::NOTIFY_DONE as i32;
        }
        let psy = api::power_supply_get_by_name(c"typec".as_ptr());
        if psy.is_null() {
            return b::NOTIFY_DONE as i32;
        }
        let mut value = power_supply_propval { intval: 0 };
        let matched = psy == data.cast();
        if matched
            && api::power_supply_get_property(
                psy,
                power_supply::POWER_SUPPLY_PROP_MODEL_NAME,
                &mut value,
            ) == 0
            && !value.strval.is_null()
        {
            PENDING_AUDIO.store(
                et7480::is_audio(kmi::ffi::c_bytes(value.strval)),
                Ordering::Release,
            );
            FreezableWork::schedule(APPLY.ptr(), 0);
        }
        api::power_supply_put(psy);
        if matched {
            b::NOTIFY_OK as i32
        } else {
            b::NOTIFY_DONE as i32
        }
    }
}
#[unsafe(no_mangle)]
extern "C" fn chopin_et7480_direction() -> i32 {
    with_state(|s| status(et7480::direction(&mut s.bus)))
}
#[unsafe(no_mangle)]
extern "C" fn chopin_et7480_register(nb: *mut b::notifier_block) -> i32 {
    if nb.is_null() {
        return -(b::EINVAL as i32);
    }
    unsafe {
        LOCK.with(|| {
            let Some(s) = STATE.ptr().read().as_ref() else {
                return -(b::EPROBE_DEFER as i32);
            };
            let rc = CHAIN.register(nb);
            if rc == 0 && s.switch.plugged() {
                if let Some(call) = (*nb).notifier_call {
                    let code = call(nb, 1, s.dev()) & 0x7fff;
                    if code > 1 {
                        CHAIN.unregister(nb);
                        return 1 - code;
                    }
                }
            }
            rc
        })
    }
}
#[unsafe(no_mangle)]
extern "C" fn chopin_et7480_unregister(nb: *mut b::notifier_block) -> i32 {
    if nb.is_null() {
        return -(b::EINVAL as i32);
    }
    unsafe { CHAIN.unregister(nb) }
}
#[unsafe(no_mangle)]
extern "C" fn et7480_get_switch_mode() -> i32 {
    with_state(|s| et7480::status(&mut s.bus)).max(0)
}
#[unsafe(no_mangle)]
extern "C" fn et7480_switch_mode(value: i32) -> i32 {
    with_state(|s| match value {
        2 | 3 => s.apply(value == 3),
        _ => -(b::EINVAL as i32),
    })
}
#[unsafe(no_mangle)]
extern "C" fn et7480_switch_event(_: *mut b::device_node, event: i32) -> i32 {
    with_state(|s| {
        if event == 3 {
            s.apply(false)
        } else {
            status(et7480::event(&mut s.bus, &mut Sleep, event))
        }
    })
}
#[unsafe(no_mangle)]
extern "C" fn et7480_reg_notifier(nb: *mut b::notifier_block, _node: *mut b::device_node) -> i32 {
    chopin_et7480_register(nb)
}

#[unsafe(no_mangle)]
extern "C" fn et7480_unreg_notifier(nb: *mut b::notifier_block, _node: *mut b::device_node) -> i32 {
    chopin_et7480_unregister(nb)
}

unsafe extern "C" fn probe(c: *mut i2c_client) -> i32 {
    unsafe {
        let dev = &raw mut (*c).dev;
        let mut bus = Bus(c);
        let switch = match et7480::init(&mut bus) {
            Ok(sw) => sw,
            Err(e) => return e.to_errno(),
        };
        let (pins, uart_on, uart_off) =
            if b::device_property_present(dev, c"pinctrl-names".as_ptr()) {
                let pins = devm_pinctrl_get(dev);
                if b::IS_ERR(pins) {
                    return b::PTR_ERR(pins) as i32;
                }
                let uart_on = pinctrl_lookup_state(pins, c"uart_enable".as_ptr());
                let uart_off = pinctrl_lookup_state(pins, c"uart_disable".as_ptr());
                for p in [uart_on, uart_off] {
                    if b::IS_ERR(p) {
                        return b::PTR_ERR(p) as i32;
                    }
                }
                (pins, uart_on, uart_off)
            } else {
                (ptr::null_mut(), ptr::null_mut(), ptr::null_mut())
            };
        let state =
            p::devm_kzalloc(dev, core::mem::size_of::<State>(), b::GFP_KERNEL).cast::<State>();
        if state.is_null() {
            return -(b::ENOMEM as i32);
        }
        state.write(State {
            bus,
            switch,
            pins,
            uart_on,
            uart_off,
        });
        let rc = (*state).apply(false);
        if rc != 0 {
            return rc;
        }
        (*PSY_NB.ptr()).notifier_call = Some(psy_notify);
        LOCK.with(|| {
            let rc = api::power_supply_reg_notifier(PSY_NB.ptr());
            if rc == 0 {
                STATE.ptr().write(state)
            }
            rc
        })
    }
}
unsafe extern "C" fn remove(_: *mut i2c_client) {
    unsafe {
        // Stop the producer before draining its worker. Detach under the API
        // lock before draining the detector, which may also be queued by callers.
        api::power_supply_unreg_notifier(PSY_NB.ptr());
        FreezableWork::drain(APPLY.ptr());
        LOCK.with(|| {
            let s = STATE.ptr().replace(ptr::null_mut());
            (*s).apply(false);
        });
        FreezableWork::drain(DETECT.ptr());
    }
}
impl kernel::Module for ChopinEt7480 {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LOCK.init(c"chopin_et7480");
            CHAIN.init(c"chopin_et7480");
            FreezableWork::init(APPLY.ptr(), audio_work);
            FreezableWork::init(DETECT.ptr(), detect);
            let driver = DRIVER.ptr();
            (*driver).probe = Some(probe);
            (*driver).remove = Some(remove);
            (*driver).driver.name = c"chopin-et7480".as_ptr();
            (*driver).driver.of_match_table = MATCHES.as_ptr();
            error::to_result(i2c::i2c_register_driver(owner.as_ptr(), driver))?;
        }
        Ok(Self)
    }
}

impl Drop for ChopinEt7480 {
    fn drop(&mut self) {
        unsafe {
            i2c::i2c_del_driver(DRIVER.ptr());
        }
    }
}
