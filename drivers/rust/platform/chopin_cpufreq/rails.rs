// SPDX-License-Identifier: GPL-2.0-only
//! MT6359P wrapper and buck-vgpu regulator callbacks.
use crate::{
    cpufreq::{PmifBus, VgpuRail, UV_STEP},
    hw_traits::{HwError, HwResult, Regmap},
    kmi::{self, regmap, regulator, sync::Storage},
    pll::{DelayUs, Window},
    State, LOCK,
};
use core::{ffi::c_void, mem, ptr};
use kernel::{bindings as b, prelude::*};

pub(super) struct Pmic(*mut b::regmap);

unsafe extern "C" fn release_wrapper(ptr: *mut c_void) {
    // SAFETY: paired with of_find_device_by_node in Pmic::get.
    unsafe { b::put_device(ptr.cast()) };
}

impl Pmic {
    pub(super) unsafe fn get(dev: *mut b::device) -> HwResult<Self> {
        // SAFETY: CONFIG_OF_DYNAMIC=n. Devres keeps the wrapper referenced
        // until after the regulator and all driver callbacks are unregistered.
        unsafe {
            let node = kmi::of::of_parse_phandle((*dev).of_node, c"xiaomi,wrapper".as_ptr(), 0);
            if node.is_null() {
                return Err(HwError::Invalid);
            }
            let wrap = kmi::ffi::of_find_device_by_node(node);
            if wrap.is_null() {
                return Err(HwError::Errno(-(b::EPROBE_DEFER as i32)));
            }
            let wrapper = &raw mut (*wrap).dev;
            check(b::devm_add_action_or_reset(
                dev,
                Some(release_wrapper),
                wrapper.cast(),
            ))?;
            let map = regmap::dev_get_regmap(wrapper, ptr::null());
            if map.is_null() {
                return Err(HwError::Errno(-(b::EPROBE_DEFER as i32)));
            }
            Ok(Self(map))
        }
    }
}

fn check(rc: i32) -> HwResult {
    if rc < 0 {
        Err(HwError::Errno(rc))
    } else {
        Ok(())
    }
}

// SAFETY: the wrapper outlives the controller and regmap serializes updates.
impl Regmap for Pmic {
    fn read(&mut self, reg: u32) -> HwResult<u32> {
        let mut value = 0;
        check(unsafe { regmap::regmap_read(self.0, reg, &mut value) })?;
        Ok(value)
    }

    fn write(&mut self, reg: u32, value: u32) -> HwResult {
        check(unsafe { regmap::regmap_write(self.0, reg, value) })
    }

    fn update_bits(&mut self, reg: u32, mask: u32, value: u32) -> HwResult {
        check(unsafe {
            regmap::regmap_update_bits_base(self.0, reg, mask, value, ptr::null_mut(), false, false)
        })
    }
}

type Rdev = *mut b::regulator_dev;

unsafe fn access(
    rdev: Rdev,
    op: impl FnOnce(&mut PmifBus<Window, DelayUs>) -> HwResult<i32>,
) -> i32 {
    // SAFETY: rdev pins the initialized state even during registration,
    // before LIVE is published. LOCK serializes all software channel users.
    unsafe {
        let state = regulator::rdev_get_drvdata(rdev).cast::<State>();
        LOCK.with(|| op(&mut (*state).controller.bus))
            .unwrap_or_else(|err| err.to_errno())
    }
}

unsafe extern "C" fn enable(rdev: Rdev) -> i32 {
    unsafe { access(rdev, |bus| VgpuRail::switch(bus, true).map(|()| 0)) }
}

unsafe extern "C" fn disable(rdev: Rdev) -> i32 {
    unsafe { access(rdev, |bus| VgpuRail::switch(bus, false).map(|()| 0)) }
}

unsafe extern "C" fn enabled(rdev: Rdev) -> i32 {
    unsafe { access(rdev, |bus| VgpuRail::enabled(bus).map(i32::from)) }
}

unsafe extern "C" fn get_sel(rdev: Rdev) -> i32 {
    unsafe { access(rdev, |bus| VgpuRail::get_sel(bus).map(i32::from)) }
}

unsafe extern "C" fn set_sel(rdev: Rdev, sel: u32) -> i32 {
    unsafe { access(rdev, |bus| VgpuRail::set_sel(bus, sel).map(|()| 0)) }
}

unsafe extern "C" fn list_voltage(_: Rdev, sel: u32) -> i32 {
    VgpuRail::voltage(sel).unwrap_or(0) as i32
}

unsafe extern "C" fn map_voltage(_: Rdev, min: i32, max: i32) -> i32 {
    VgpuRail::selector(min, max).map_or_else(|err| err.to_errno(), |sel| sel as i32)
}

static OPS: regulator::regulator_ops = regulator::regulator_ops {
    list_voltage: Some(list_voltage),
    map_voltage: Some(map_voltage),
    set_voltage_sel: Some(set_sel),
    get_voltage_sel: Some(get_sel),
    enable: Some(enable),
    disable: Some(disable),
    is_enabled: Some(enabled),
    // SAFETY: absent C callbacks are null.
    ..unsafe { mem::zeroed() }
};
static DESC: Storage<regulator::regulator_desc> = Storage::zeroed();

pub(super) unsafe fn init(owner: &'static ThisModule) {
    // SAFETY: initialized once at module init, immutable after publication.
    unsafe {
        DESC.ptr().write(regulator::regulator_desc {
            name: c"7_vbuck1".as_ptr(),
            of_match: c"buck-vgpu".as_ptr(),
            type_: regulator::REGULATOR_VOLTAGE,
            owner: owner.as_ptr(),
            ops: &OPS,
            n_voltages: 192,
            uV_step: UV_STEP,
            ..mem::zeroed()
        });
    }
}

pub(super) unsafe fn register(dev: *mut b::device, state: *mut State) -> HwResult {
    // SAFETY: devres unregisters the regulator before freeing its driver data.
    unsafe {
        let cfg = regulator::regulator_config {
            dev,
            driver_data: state.cast(),
            ..mem::zeroed()
        };
        let rdev = regulator::devm_regulator_register(dev, DESC.ptr(), &cfg);
        if rdev.is_null() {
            return Err(HwError::Errno(-(b::ENOMEM as i32)));
        }
        kernel::error::from_err_ptr(rdev)
            .map(|_| ())
            .map_err(|err| HwError::Errno(err.to_errno()))
    }
}
