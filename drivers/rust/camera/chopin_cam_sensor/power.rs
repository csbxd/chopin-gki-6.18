// SPDX-License-Identifier: GPL-2.0-only
//! One checked, sleeping lock covers publication, file ownership and all I2C.
use crate::{
    af::Focus,
    cam_sensor::{CameraRail, Channel, Motor, Power, PowerIo, Sensor, Step, CHANNELS, SENSORS},
    hw_traits::{Delay, HwError, HwResult, Regmap},
    kmi::{self, gpio, i2c, regmap},
    sensors::Bus,
};
use core::{
    ffi::{c_char, c_void},
    ptr::null_mut,
};
use kernel::{bindings as b, error};
const INVALID: i32 = -(b::EINVAL as i32);
const NO_DEVICE: i32 = -(b::ENODEV as i32);
const IO_UV: i32 = 1_800_000;
#[allow(improper_ctypes)]
unsafe extern "C" {
    fn i2c_get_adapter(nr: i32) -> *mut i2c::i2c_adapter;
    fn i2c_put_adapter(adapter: *mut i2c::i2c_adapter);
    fn devm_pinctrl_get(dev: *mut b::device) -> *mut c_void;
    fn pinctrl_lookup_state(pinctrl: *mut c_void, name: *const c_char) -> *mut c_void;
    fn pinctrl_select_state(pinctrl: *mut c_void, state: *mut c_void) -> i32;
    fn devm_gpiod_get_index(
        dev: *mut b::device,
        name: *const c_char,
        index: u32,
        flags: gpio::gpiod_flags,
    ) -> *mut b::gpio_desc;
    fn syscon_regmap_lookup_by_phandle(
        node: *mut b::device_node,
        name: *const c_char,
    ) -> *mut b::regmap;
    fn chopin_wl2866d_set(chip: u32, ldo: u32, on: bool) -> i32;
    fn chopin_wl2866d_set_voltage(chip: u32, ldo: u32, min_uv: u32, max_uv: u32) -> i32;
}

// Protect both publication and all device state through removal.
struct CheckedMutex<T> {
    lock: kmi::sync::Mutex,
    value: kmi::sync::Storage<Option<T>>,
    initialized: core::sync::atomic::AtomicBool,
}
impl<T: 'static> CheckedMutex<T> {
    const fn new() -> Self {
        Self {
            lock: kmi::sync::Mutex::new(),
            value: kmi::sync::Storage::zeroed(),
            initialized: core::sync::atomic::AtomicBool::new(false),
        }
    }
    // SAFETY: called once from module init before registration.
    unsafe fn init(&'static self, name: &'static core::ffi::CStr) {
        unsafe {
            self.lock.init(name);
            self.value.ptr().write(None);
        }
        self.initialized
            .store(true, core::sync::atomic::Ordering::Release);
    }
    fn with(&'static self, f: impl FnOnce(&mut Option<T>) -> i32) -> i32 {
        if !self.initialized.load(core::sync::atomic::Ordering::Acquire) {
            return -(b::ENODEV as i32);
        }
        // SAFETY: only a scoped borrow escapes the initialized storage.
        unsafe { self.lock.with(|| f(&mut *self.value.ptr())) }
    }
}
static CAMERA: CheckedMutex<Camera> = CheckedMutex::new();
pub(crate) unsafe fn init() {
    unsafe { CAMERA.init(c"chopin_cam_sensor") }
}
struct Camera {
    hw: Hardware,
    slots: [Slot; 4],
    focus: Focus,
}
struct Hardware {
    io: *mut b::regulator,
    top: *mut b::regmap,
    pdn: *mut b::gpio_desc,
    pins: *mut c_void,
    standby: *mut c_void,
    clocks: u32,
    pdc: *mut crate::cam_sensor::Pdc,
}
#[derive(Clone, Copy, PartialEq)]
enum Vote {
    Released,
    Held,
}
struct Slot {
    sensor: Sensor,
    bus: Bus,
    reset: *mut b::gpio_desc,
    pin: *mut c_void,
    pin8: *mut c_void,
    drive8: bool,
    power: Power,
    clock: Vote,
    isp: Vote,
    owner: Option<core::ptr::NonNull<b::file>>,
    session: crate::cam_sensor::Session,
}
impl Slot {
    fn held(&self) -> bool {
        self.owner.is_some() || self.isp == Vote::Held
    }
}
impl Drop for Slot {
    fn drop(&mut self) {
        if !self.bus.adapter.is_null() {
            unsafe { i2c_put_adapter(self.bus.adapter) }
        }
    }
}
unsafe fn resources(dev: *mut b::device) -> kernel::error::Result<Camera> {
    // SAFETY: called synchronously during probe, before publishing any handles.
    unsafe {
        let mut hw = Hardware {
            io: null_mut(),
            top: null_mut(),
            pdn: null_mut(),
            pins: null_mut(),
            standby: null_mut(),
            clocks: 0,
            pdc: kmi::platform::devm_kzalloc(
                dev,
                core::mem::size_of::<crate::cam_sensor::Pdc>(),
                b::GFP_KERNEL,
            )
            .cast(),
        };
        let mut slots = SENSORS.map(|sensor| Slot {
            sensor,
            bus: Bus::default(),
            reset: null_mut(),
            pin: null_mut(),
            pin8: null_mut(),
            drive8: false,
            power: Power::Off,
            clock: Vote::Released,
            isp: Vote::Released,
            owner: None,
            session: Default::default(),
        });
        if hw.pdc.is_null() {
            return Err(error::code::ENOMEM);
        }
        hw.io = error::from_err_ptr(b::devm_regulator_get(dev, c"io".as_ptr()))?;
        error::to_result(b::regulator_set_voltage(hw.io, IO_UV, IO_UV))?;
        if b::regulator_get_voltage(hw.io) != IO_UV {
            return Err(error::code::EIO);
        }
        hw.top = error::from_err_ptr(syscon_regmap_lookup_by_phandle(
            (*dev).of_node,
            c"xiaomi,top".as_ptr(),
        ))?;
        hw.pdn = error::from_err_ptr(devm_gpiod_get_index(
            dev,
            c"macro-enable".as_ptr(),
            0,
            gpio::GPIOD_OUT_LOW,
        ))?;
        hw.pins = error::from_err_ptr(devm_pinctrl_get(dev))?;
        hw.standby = error::from_err_ptr(pinctrl_lookup_state(hw.pins, c"standby".as_ptr()))?;
        for (i, (slot, name)) in slots
            .iter_mut()
            .zip([c"main", c"front", c"macro", c"wide"])
            .enumerate()
        {
            slot.reset = error::from_err_ptr(devm_gpiod_get_index(
                dev,
                c"reset".as_ptr(),
                i as u32,
                gpio::GPIOD_OUT_HIGH,
            ))?;
            slot.pin = error::from_err_ptr(pinctrl_lookup_state(hw.pins, name.as_ptr()))?;
        }
        for (slot, name) in slots.iter_mut().zip([c"main8", c"front8"]) {
            slot.pin8 = error::from_err_ptr(pinctrl_lookup_state(hw.pins, name.as_ptr()))?;
        }
        error::to_result(pinctrl_select_state(hw.pins, hw.standby))?;

        let np = kmi::of::of_parse_phandle((*dev).of_node, c"xiaomi,sensors".as_ptr(), 2);
        if !np.is_null() {
            let node = kmi::ffi::Borrowed::new(np);
            if node.compatible(c"xiaomi,k10a-ov02b10") || node.compatible(c"ovti,ov02b10") {
                let addr = node.read_u32(c"reg").map_err(error::Error::from_errno)?;
                if !(8..=0x77).contains(&addr) {
                    return Err(error::code::EINVAL);
                }
                slots[2].sensor = Sensor::Ov02b10(addr as u16);
            }
        }
        let af = kmi::of::of_parse_phandle((*dev).of_node, c"xiaomi,main-af".as_ptr(), 0);
        let motor =
            if !af.is_null() && kmi::ffi::Borrowed::new(af).compatible(c"xiaomi,k10a-gt9772") {
                Motor::Gt9772
            } else {
                Motor::Dw9800v
            };
        for (slot, cfg) in slots.iter_mut().zip(&CHANNELS) {
            slot.bus.allocate(dev)?;
            slot.bus.adapter = i2c_get_adapter(cfg.bus());
            if slot.bus.adapter.is_null() {
                return Err(error::Error::from_errno(-(b::EPROBE_DEFER as i32)));
            }
        }
        Ok(Camera {
            hw,
            slots,
            focus: Focus::new(motor),
        })
    }
}
pub(crate) unsafe extern "C" fn probe(pd: *mut b::platform_device) -> i32 {
    CAMERA.with(|slot| {
        if slot.is_some() {
            return -(b::EBUSY as i32);
        }
        match unsafe { resources(&raw mut (*pd).dev) } {
            Ok(cam) => {
                *slot = Some(cam);
                0
            }
            Err(e) => e.to_errno(),
        }
    })
}
pub(crate) fn errno(result: HwResult) -> i32 {
    result.map_or_else(|e| e.to_errno(), |()| 0)
}
fn check(rc: i32) -> HwResult {
    if rc < 0 {
        Err(HwError::Errno(rc))
    } else {
        Ok(())
    }
}
pub(crate) fn rail(rail: CameraRail, on: bool) -> HwResult {
    let (chip, ldo, uv) = rail.channel();
    if CameraRail::from_indices(chip, ldo) != Some(rail) {
        return Err(HwError::Invalid);
    }
    unsafe {
        if on {
            check(chopin_wl2866d_set_voltage(chip, ldo, uv, uv))?
        }
        check(chopin_wl2866d_set(chip, ldo, on))
    }
}
impl Delay for Hardware {
    fn delay_us(&mut self, us: u32) {
        unsafe { b::__udelay(us as _) }
    }
}
impl Regmap for Hardware {
    fn read(&mut self, reg: u32) -> HwResult<u32> {
        let mut value = 0;
        check(unsafe { regmap::regmap_read(self.top, reg, &mut value) })?;
        Ok(value)
    }
    fn write(&mut self, reg: u32, value: u32) -> HwResult {
        check(unsafe { regmap::regmap_write(self.top, reg, value) })
    }
    fn update_bits(&mut self, _: u32, _: u32, _: u32) -> HwResult {
        Err(HwError::Invalid)
    }
}
struct Port<'a> {
    hw: &'a mut Hardware,
    slot: &'a mut Slot,
    focus: &'a mut Focus,
    cfg: &'static Channel,
    index: usize,
}
impl Delay for Port<'_> {
    fn delay_us(&mut self, us: u32) {
        self.slot.bus.delay_us(us)
    }
}
impl PowerIo for Port<'_> {
    fn apply(&mut self, step: Step, on: bool) -> HwResult {
        unsafe {
            match step {
                Step::Io => {
                    return check(if on {
                        b::regulator_enable(self.hw.io)
                    } else {
                        b::regulator_disable(self.hw.io)
                    })
                }
                Step::Rail(r) => return rail(r, on),
                Step::Pdn => gpio::gpiod_set_value_cansleep(self.hw.pdn, i32::from(on)),
                Step::Reset => gpio::gpiod_set_value_cansleep(self.slot.reset, i32::from(!on)),
                Step::Clock if self.slot.clock == Vote::Released => return self.clock(on),
                Step::Clock => {}
            }
        }
        Ok(())
    }
}
impl Port<'_> {
    fn clock(&mut self, on: bool) -> HwResult {
        let bit = 1u32.wrapping_shl(self.index as u32);
        let select = |pins, state| check(unsafe { pinctrl_select_state(pins, state) });
        if on {
            self.cfg.mclk(self.hw, true)?;
            select(
                self.hw.pins,
                if self.slot.drive8 {
                    self.slot.pin8
                } else {
                    self.slot.pin
                },
            )?;
            self.hw.clocks |= bit;
            Ok(())
        } else {
            let standby = if self.hw.clocks & !bit == 0 {
                select(self.hw.pins, self.hw.standby)
            } else {
                Ok(())
            };
            self.cfg.mclk(self.hw, false)?;
            self.hw.clocks &= !bit;
            standby
        }
    }
    fn transition(&mut self, on: bool) -> HwResult {
        let mut power = core::mem::take(&mut self.slot.power);
        let result = if on {
            power.up(self.cfg, self)
        } else {
            let park = if self.index == 0 {
                self.focus.park(&mut self.slot.bus)
            } else {
                Ok(())
            };
            park.and(power.down(self.cfg, self))
        };
        self.slot.power = power;
        result
    }
    fn idle(&mut self) -> HwResult {
        if self.slot.held() {
            Ok(())
        } else {
            self.transition(false)
        }
    }
    fn identify(&mut self, file: *mut b::file) -> HwResult {
        let owner = core::ptr::NonNull::new(file);
        if owner.is_some() && self.slot.owner.is_some() {
            return if self.slot.owner == owner {
                Ok(())
            } else {
                Err(HwError::Busy)
            };
        }
        self.transition(true)?;
        let sensor = self.slot.sensor;
        let result = sensor.identify(&mut self.slot.bus).and_then(|()| {
            if owner.is_some() {
                // SAFETY: zero-valid devm cache is exclusive under CAMERA.
                crate::sensors::program(sensor, &mut self.slot.bus, unsafe { &mut *self.hw.pdc })?;
                self.slot.session = Default::default();
                self.slot.owner = owner;
            }
            Ok(())
        });
        result.and(self.idle())
    }
    fn close(&mut self, file: *mut b::file) -> HwResult {
        if self.slot.owner.is_some_and(|f| f.as_ptr() != file) {
            return Err(HwError::Busy);
        }
        let stop = if self.slot.session.streaming {
            crate::sensors::stream(
                self.slot.sensor,
                &mut self.slot.bus,
                &mut self.slot.session,
                self.index,
                false,
            )
        } else {
            Ok(())
        };
        self.slot.session.streaming = false;
        self.slot.session.mode_set = false;
        self.slot.owner = None;
        stop.and(self.idle())
    }
}
fn with_slot(index: u32, f: impl FnOnce(&mut Port<'_>) -> HwResult) -> i32 {
    CAMERA.with(|device| {
        let Some(cam) = device else { return NO_DEVICE };
        let index = index as usize;
        let Some((slot, cfg)) = cam.slots.get_mut(index).zip(CHANNELS.get(index)) else {
            return INVALID;
        };
        errno(f(&mut Port {
            hw: &mut cam.hw,
            slot,
            focus: &mut cam.focus,
            cfg,
            index,
        }))
    })
}
pub(crate) fn active() -> i32 {
    CAMERA.with(|device| {
        device.as_ref().map_or(0, |cam| {
            cam.slots.iter().enumerate().fold(0, |mask, (i, s)| {
                mask | (i32::from(s.held() || s.clock == Vote::Held || s.power != Power::Off)
                    .wrapping_shl(i as u32))
            })
        })
    })
}
pub(crate) fn set(slot: u32, on: bool) -> i32 {
    with_slot(slot, |ch| {
        if on {
            ch.transition(true)?;
            ch.slot.isp = Vote::Held;
        } else {
            ch.slot.isp = Vote::Released;
        }
        ch.idle()
    })
}
pub(crate) fn mclk(slot: u32, on: bool, rate: u32) -> i32 {
    if on && rate != 24_000_000 {
        return INVALID;
    }
    with_slot(slot, |ch| {
        if (ch.slot.clock == Vote::Held) == on {
            return Ok(());
        }
        if !ch.slot.held() {
            if let Err(e) = ch.clock(on) {
                if on {
                    ch.clock(false)?
                }
                return Err(e);
            }
        }
        ch.slot.clock = if on { Vote::Held } else { Vote::Released };
        Ok(())
    })
}
pub(crate) fn drive(slot: u32, value: u32) -> i32 {
    with_slot(slot, |ch| {
        if value > 4 {
            return Err(HwError::Range);
        }
        ch.slot.drive8 = !ch.slot.pin8.is_null() && value == 3;
        Ok(())
    })
}
pub(crate) fn identify(slot: u32) -> i32 {
    open(slot, null_mut())
}
pub(crate) fn open(slot: u32, file: *mut b::file) -> i32 {
    with_slot(slot, |ch| ch.identify(file))
}
pub(crate) fn close(slot: u32, file: *mut b::file) -> i32 {
    with_slot(slot, |ch| ch.close(file))
}
pub(crate) unsafe extern "C" fn release(_: *mut b::inode, file: *mut b::file) -> i32 {
    let mut first = 0;
    for index in 0..4 {
        let rc = with_slot(index, |ch| {
            if ch.slot.owner == core::ptr::NonNull::new(file) {
                ch.close(file)
            } else {
                Ok(())
            }
        });
        if first == 0 {
            first = rc
        }
    }
    first
}
pub(crate) fn with_session(
    slot: u32,
    file: *mut b::file,
    f: impl FnOnce(Sensor, &mut Bus, &mut crate::cam_sensor::Session) -> HwResult,
) -> i32 {
    with_slot(slot, |ch| {
        if !file.is_null() && ch.slot.owner != core::ptr::NonNull::new(file) {
            return Err(HwError::Errno(-13));
        }
        f(ch.slot.sensor, &mut ch.slot.bus, &mut ch.slot.session)
    })
}
pub(crate) fn video_floor(
    slot: u32,
    file: *mut b::file,
    scenario: usize,
    rate: u64,
    mode: &crate::sensor_info::Mode,
) -> i32 {
    with_slot(slot, |ch| {
        // Discovery probes validate the pair without changing another opener's timing.
        if slot >= 2 || ch.slot.owner != core::ptr::NonNull::new(file) {
            return Ok(());
        }
        ch.slot.session.floor(
            ch.slot.sensor,
            &mut ch.slot.bus,
            scenario,
            rate,
            (mode.period, mode.pclk, mode.fps10),
        )
    })
}
pub(crate) fn timing(slot: u32) -> Result<(usize, u32), i32> {
    let mut out = None;
    let rc = with_slot(slot, |ch| {
        let s = &ch.slot.session;
        out = Some((s.scenario, if ch.slot.held() { s.frame_lines } else { 0 }));
        Ok(())
    });
    out.ok_or(rc)
}
pub(crate) fn sensor(slot: u32) -> Result<Sensor, i32> {
    let mut value = None;
    let rc = with_slot(slot, |ch| {
        value = Some(ch.slot.sensor);
        Ok(())
    });
    value.ok_or(rc)
}
pub(crate) fn calibration(index: u32, offset: u32, bytes: &mut [u8]) -> i32 {
    with_slot(index, |ch| {
        if !ch.slot.held() {
            ch.transition(true)?;
        }
        crate::cam_sensor::calibration(&mut ch.slot.bus, ch.index, offset, bytes).and(ch.idle())
    })
}
pub(crate) fn focus(f: impl FnOnce(&mut Focus, &mut Bus, bool) -> i32) -> i32 {
    let mut result = 0;
    let rc = with_slot(0, |ch| {
        let held = ch.slot.held();
        result = f(ch.focus, &mut ch.slot.bus, held);
        Ok(())
    });
    if rc < 0 {
        rc
    } else {
        result
    }
}
pub(crate) unsafe extern "C" fn remove(_: *mut b::platform_device) {
    CAMERA.with(|device| {
        let Some(mut cam) = device.take() else {
            return 0;
        };
        for (index, (slot, cfg)) in (0..CHANNELS.len()).zip(cam.slots.iter_mut().zip(&CHANNELS)) {
            let mut ch = Port {
                hw: &mut cam.hw,
                slot,
                focus: &mut cam.focus,
                cfg,
                index,
            };
            if ch.transition(false).is_err() {
                kernel::pr_err!("sensor power down failed\n");
            }
            if ch.slot.clock == Vote::Held && ch.clock(false).is_err() {
                kernel::pr_err!("sensor clock stop failed\n");
            }
        }
        0
    });
}
