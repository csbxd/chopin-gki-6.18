// SPDX-License-Identifier: GPL-2.0-only
//! WL2866D1 and WL2866D2 camera and display rail controller.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
#[path = "../../hw/src/wl2866d.rs"]
pub mod wl2866d;

use core::{
    ffi::{c_char, CStr},
    mem, ptr,
};
use kernel::{bindings as b, error, prelude::*};
use kmi::{
    i2c::{self, i2c_client, i2c_driver},
    platform as p, regulator as r,
    sync::{Mutex, Storage},
};

module! {
    type: ChopinWl2866d,
    name: "chopin_wl2866d",
    authors: ["Chopin"],
    description: "WL2866D camera and display regulators",
    license: "GPL",
    alias: [
        "of:N*T*Cxiaomi,k10a-wl2866d1", "of:N*T*Cxiaomi,k10a-wl2866d1C*",
        "of:N*T*Cxiaomi,k10a-wl2866d2", "of:N*T*Cxiaomi,k10a-wl2866d2C*",
        "of:N*T*Cwillsemi,wl2866d1", "of:N*T*Cwillsemi,wl2866d1C*",
        "of:N*T*Cwillsemi,wl2866d2", "of:N*T*Cwillsemi,wl2866d2C*",
    ],
}

const EINVAL: i32 = -(b::EINVAL as i32);
use hw_traits::{HwError, HwResult, I2cBus};
use wl2866d::Outputs;
const MATCH_NAMES: [&CStr; 4] = [
    c"wl2866d-dvdd1",
    c"wl2866d-dvdd2",
    c"wl2866d-avdd1",
    c"wl2866d-avdd2",
];

struct ChopinWl2866d;
struct Client(*mut i2c_client);
impl I2cBus for Client {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        // SAFETY: bound client, serialized by LOCK after probe. Only SMBus
        // byte-data operations are valid for this chip.
        unsafe {
            if (*self.0).addr != addr {
                return Err(HwError::Invalid);
            }
            let rc = match (tx, rx) {
                ([reg], [value]) => {
                    let byte = i2c::i2c_smbus_read_byte_data(self.0, *reg);
                    if byte >= 0 {
                        *value = byte as u8;
                    }
                    byte
                }
                ([reg, value], []) => i2c::i2c_smbus_write_byte_data(self.0, *reg, *value),
                _ => return Err(HwError::Invalid),
            };
            if rc < 0 {
                Err(HwError::Errno(rc))
            } else {
                Ok(())
            }
        }
    }
}
struct Chip {
    bus: Client,
    outputs: Outputs,
    descs: [r::regulator_desc; 4],
}
static LOCK: Mutex = Mutex::new();
static CHIPS: Storage<[*mut Chip; 2]> = Storage::zeroed();
static OWNER: Storage<*mut b::module> = Storage::zeroed();
static DRIVER: Storage<i2c_driver> = Storage::zeroed();
static MATCHES: p::Matches<5> = p::Matches::new([
    c"xiaomi,k10a-wl2866d1",
    c"xiaomi,k10a-wl2866d2",
    c"willsemi,wl2866d1",
    c"willsemi,wl2866d2",
    c"",
]);
static OPS: r::regulator_ops = r::regulator_ops {
    enable: Some(reg_enable),
    disable: Some(reg_disable),
    is_enabled: Some(reg_is_enabled),
    list_voltage: Some(reg_list_voltage),
    get_voltage_sel: Some(reg_get_sel),
    set_voltage_sel: Some(reg_set_sel),
    ..unsafe { mem::zeroed() }
};

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn of_get_regulator_init_data(
        dev: *mut b::device,
        node: *mut b::device_node,
        desc: *const r::regulator_desc,
    ) -> *mut r::regulator_init_data;
}

fn status(result: HwResult) -> i32 {
    result.map_or_else(|e| e.to_errno(), |_| 0)
}

// Access only these two fields: the regulator core may hold references to descs.
unsafe fn output(
    chip: *mut Chip,
    i: usize,
    f: impl FnOnce(&mut Outputs, &mut Client, usize) -> HwResult,
) -> i32 {
    unsafe { status(f(&mut (*chip).outputs, &mut (*chip).bus, i)) }
}

fn with_chip(chip: u32, ldo: u32, f: impl FnOnce(*mut Chip, usize) -> i32) -> i32 {
    if !(1..=2).contains(&chip) || !(1..=4).contains(&ldo) {
        return EINVAL;
    }
    unsafe {
        LOCK.with(|| {
            let ptr = *CHIPS
                .ptr()
                .cast::<*mut Chip>()
                .add(chip.wrapping_sub(1) as usize);
            if ptr.is_null() {
                return -(b::EPROBE_DEFER as i32);
            }
            f(ptr, ldo.wrapping_sub(1) as usize)
        })
    }
}

/// Acquire or release a helper reference on the specified output.
#[unsafe(no_mangle)]
pub extern "C" fn chopin_wl2866d_set(chip: u32, ldo: u32, on: bool) -> i32 {
    with_chip(chip, ldo, |p, i| unsafe {
        output(p, i, |out, bus, i| out.helper_vote(bus, i, on))
    })
}

/// Program the lowest selectable voltage in the given range.
#[unsafe(no_mangle)]
pub extern "C" fn chopin_wl2866d_set_voltage(chip: u32, ldo: u32, min: u32, max: u32) -> i32 {
    with_chip(chip, ldo, |p, i| unsafe {
        output(p, i, |out, bus, i| {
            out.set_sel(bus, i, wl2866d::select(i, min, max)?)
        })
    })
}

/// Acquire or release the display rail on WL2866D2.
#[unsafe(no_mangle)]
pub extern "C" fn chopin_wl2866d2_dvdd2_set(on: bool) -> i32 {
    chopin_wl2866d_set(2, 2, on)
}

fn with_reg(rdev: *mut b::regulator_dev, f: impl FnOnce(*mut Chip, usize) -> i32) -> i32 {
    // Every registered descriptor is owned by this driver and has an ID in 0..4.
    unsafe {
        LOCK.with(|| {
            f(
                r::rdev_get_drvdata(rdev).cast(),
                r::rdev_get_id(rdev) as usize,
            )
        })
    }
}

fn reg_switch(rdev: *mut b::regulator_dev, on: bool) -> i32 {
    with_reg(rdev, |p, i| unsafe {
        output(p, i, |out, bus, i| out.regulator_vote(bus, i, on))
    })
}

unsafe extern "C" fn reg_enable(rdev: *mut b::regulator_dev) -> i32 {
    reg_switch(rdev, true)
}
unsafe extern "C" fn reg_disable(rdev: *mut b::regulator_dev) -> i32 {
    reg_switch(rdev, false)
}
unsafe extern "C" fn reg_is_enabled(rdev: *mut b::regulator_dev) -> i32 {
    // Report the framework's vote so a helper-only enable cannot make the
    // regulator core skip its first enable callback.
    with_reg(rdev, |p, i| unsafe {
        (*p).outputs
            .framework(i)
            .map_or_else(|e| e.to_errno(), i32::from)
    })
}
unsafe extern "C" fn reg_list_voltage(rdev: *mut b::regulator_dev, code: u32) -> i32 {
    let Ok(code) = u8::try_from(code) else {
        return EINVAL;
    };
    wl2866d::voltage(unsafe { r::rdev_get_id(rdev) } as usize, code)
        .map_or_else(|e| e.to_errno(), |v| v as i32)
}
unsafe extern "C" fn reg_get_sel(rdev: *mut b::regulator_dev) -> i32 {
    with_reg(rdev, |p, i| unsafe {
        (*p).outputs
            .get_sel(&mut (*p).bus, i)
            .map_or_else(|e| e.to_errno(), i32::from)
    })
}
unsafe extern "C" fn reg_set_sel(rdev: *mut b::regulator_dev, code: u32) -> i32 {
    let Ok(code) = u8::try_from(code) else {
        return EINVAL;
    };
    with_reg(rdev, |p, i| unsafe {
        output(p, i, |out, bus, i| out.set_sel(bus, i, code))
    })
}

unsafe fn register_outputs(chip: *mut Chip, dev: *mut b::device, node: *mut b::device_node) -> i32 {
    unsafe {
        let group = b::of_get_child_by_name(node, c"regulators".as_ptr());
        let parent = if group.is_null() { node } else { group };
        let mut child = ptr::null_mut();
        let mut seen = 0u8;
        // GKI arm64 has CONFIG_OF_DYNAMIC=n, so node puts are no-ops.
        loop {
            child = b::of_get_next_available_child(parent, child);
            if child.is_null() {
                break;
            }
            let mut name: *const c_char = ptr::null();
            let has_name =
                b::of_property_read_string(child, c"regulator-name".as_ptr(), &mut name) == 0;
            let mut offset = 0u16;
            let index = if b::of_property_read_variable_u16_array(
                child,
                c"offset".as_ptr(),
                &mut offset,
                1,
                1,
            ) >= 0
            {
                usize::from(offset)
            } else if let Some(i) = [c"ldo1", c"ldo2", c"ldo3", c"ldo4"]
                .iter()
                .position(|n| b::of_node_name_eq(child, n.as_ptr()))
            {
                i
            } else if has_name {
                let name = kmi::ffi::c_bytes(name);
                let Some(i) = MATCH_NAMES.iter().position(|n| n.to_bytes() == name) else {
                    continue;
                };
                i
            } else {
                continue;
            };
            let Some(default_name) = MATCH_NAMES.get(index) else {
                return EINVAL;
            };
            let mask = 1u8.wrapping_shl(index as u32);
            if seen & mask != 0 {
                return EINVAL;
            }
            seen |= mask;
            let desc = (&raw mut (*chip).descs)
                .cast::<r::regulator_desc>()
                .add(index);
            desc.write(r::regulator_desc {
                name: if has_name {
                    name
                } else {
                    default_name.as_ptr()
                },
                id: index as i32,
                n_voltages: 256,
                type_: r::REGULATOR_VOLTAGE,
                ops: &OPS,
                owner: *OWNER.ptr(),
                ..mem::zeroed()
            });
            let init = of_get_regulator_init_data(dev, child, desc);
            if init.is_null() {
                return -(b::ENOMEM as i32);
            }
            let mut initial = 0;
            if kmi::of::of_property_read_u32(child, c"init-voltage".as_ptr(), &mut initial) == 0
                && initial != 0
            {
                let mut max = u32::MAX;
                kmi::of::of_property_read_u32(child, c"regulator-max-microvolt".as_ptr(), &mut max);
                let rc = LOCK.with(|| {
                    output(chip, index, |out, bus, i| {
                        out.set_sel(bus, i, wl2866d::select(i, initial, max)?)
                    })
                });
                if rc < 0 {
                    return rc;
                }
            }
            let config = r::regulator_config {
                dev,
                init_data: init,
                driver_data: chip.cast(),
                of_node: child,
                regmap: ptr::null_mut(),
                ena_gpiod: ptr::null_mut(),
            };
            if let Err(e) = error::from_err_ptr(r::devm_regulator_register(dev, desc, &config)) {
                return e.to_errno();
            }
        }
    }
    0
}

unsafe extern "C" fn probe(client: *mut i2c_client) -> i32 {
    unsafe {
        let dev = &raw mut (*client).dev;
        let node = (*dev).of_node;
        let second = [c"xiaomi,k10a-wl2866d2", c"willsemi,wl2866d2"]
            .iter()
            .any(|name| b::of_device_is_compatible(node, name.as_ptr()) != 0);
        let mut bus = Client(client);
        let outputs = match Outputs::probe(&mut bus, (*client).addr, second) {
            Ok(out) => out,
            Err(e) => return e.to_errno(),
        };
        let chip = p::devm_kzalloc(dev, mem::size_of::<Chip>(), b::GFP_KERNEL).cast::<Chip>();
        if chip.is_null() {
            return -(b::ENOMEM as i32);
        }
        (&raw mut (*chip).bus).write(bus);
        (&raw mut (*chip).outputs).write(outputs);
        let rc = register_outputs(chip, dev, node);
        if rc < 0 {
            return rc;
        }
        i2c::i2c_set_clientdata(client, chip.cast());
        LOCK.with(|| {
            let slot = CHIPS.ptr().cast::<*mut Chip>().add(second as usize);
            if !(*slot).is_null() {
                return -(b::EBUSY as i32);
            }
            *slot = chip;
            0
        })
    }
}

unsafe extern "C" fn remove(client: *mut i2c_client) {
    // Wait for in-flight helper I/O before the managed allocation is freed.
    unsafe {
        let chip = i2c::i2c_get_clientdata(client).cast::<Chip>();
        LOCK.with(|| {
            for slot in &mut *CHIPS.ptr() {
                if *slot == chip {
                    *slot = ptr::null_mut();
                }
            }
        });
    }
}

impl kernel::Module for ChopinWl2866d {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LOCK.init(c"chopin_wl2866d");
            OWNER.ptr().write(owner.as_ptr());
            let drv = DRIVER.ptr();
            (*drv).probe = Some(probe);
            (*drv).remove = Some(remove);
            (*drv).driver.name = c"chopin_wl2866d".as_ptr();
            (*drv).driver.of_match_table = MATCHES.as_ptr();
            error::to_result(i2c::i2c_register_driver(owner.as_ptr(), drv))?;
        }
        Ok(Self)
    }
}
impl Drop for ChopinWl2866d {
    fn drop(&mut self) {
        unsafe { i2c::i2c_del_driver(DRIVER.ptr()) };
    }
}
