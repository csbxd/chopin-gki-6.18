// SPDX-License-Identifier: GPL-2.0-only
#![allow(non_snake_case)]
use super::ffi::Borrowed;
pub(crate) use b::{
    devm_regulator_get, regulator_disable, regulator_enable, regulator_get_voltage,
    regulator_set_voltage,
};
use core::ffi::{c_char, c_void};
use kernel::bindings as b;

opaque!(regulator_init_data, 256);

pub(crate) type regulator_type = u32;
pub(crate) const REGULATOR_VOLTAGE: regulator_type = 0;
pub(crate) const REGULATOR_CURRENT: regulator_type = 1;

#[repr(C)]
pub(crate) struct regulator_desc {
    pub(crate) name: *const c_char,
    pub(crate) supply_name: *const c_char,
    pub(crate) of_match: *const c_char,
    pub(crate) of_match_full_name: bool,
    pub(crate) regulators_node: *const c_char,
    pub(crate) of_parse_cb: Option<
        unsafe extern "C" fn(
            *mut b::device_node,
            *const regulator_desc,
            *mut regulator_config,
        ) -> i32,
    >,
    pub(crate) init_cb:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, *mut regulator_config) -> i32>,
    pub(crate) id: i32,
    /// Bit 0 only. Keep the remaining bits zero.
    pub(crate) continuous_voltage_range: u32,
    pub(crate) n_voltages: u32,
    pub(crate) n_current_limits: u32,
    pub(crate) ops: *const regulator_ops,
    pub(crate) irq: i32,
    pub(crate) type_: regulator_type,
    pub(crate) owner: *mut b::module,
    pub(crate) min_uV: u32,
    pub(crate) uV_step: u32,
    pub(crate) linear_min_sel: u32,
    pub(crate) fixed_uV: i32,
    pub(crate) ramp_delay: u32,
    pub(crate) min_dropout_uV: i32,
    pub(crate) linear_ranges: *const linear_range,
    pub(crate) linear_range_selectors_bitfield: *const u32,
    pub(crate) n_linear_ranges: i32,
    pub(crate) volt_table: *const u32,
    pub(crate) curr_table: *const u32,
    pub(crate) vsel_range_reg: u32,
    pub(crate) vsel_range_mask: u32,
    pub(crate) range_applied_by_vsel: bool,
    pub(crate) vsel_reg: u32,
    pub(crate) vsel_mask: u32,
    pub(crate) vsel_step: u32,
    pub(crate) csel_reg: u32,
    pub(crate) csel_mask: u32,
    pub(crate) apply_reg: u32,
    pub(crate) apply_bit: u32,
    pub(crate) enable_reg: u32,
    pub(crate) enable_mask: u32,
    pub(crate) enable_val: u32,
    pub(crate) disable_val: u32,
    pub(crate) enable_is_inverted: bool,
    pub(crate) bypass_reg: u32,
    pub(crate) bypass_mask: u32,
    pub(crate) bypass_val_on: u32,
    pub(crate) bypass_val_off: u32,
    pub(crate) active_discharge_on: u32,
    pub(crate) active_discharge_off: u32,
    pub(crate) active_discharge_mask: u32,
    pub(crate) active_discharge_reg: u32,
    pub(crate) soft_start_reg: u32,
    pub(crate) soft_start_mask: u32,
    pub(crate) soft_start_val_on: u32,
    pub(crate) pull_down_reg: u32,
    pub(crate) pull_down_mask: u32,
    pub(crate) pull_down_val_on: u32,
    pub(crate) ramp_reg: u32,
    pub(crate) ramp_mask: u32,
    pub(crate) ramp_delay_table: *const u32,
    pub(crate) n_ramp_values: u32,
    pub(crate) enable_time: u32,
    pub(crate) off_on_delay: u32,
    pub(crate) poll_enabled_time: u32,
    pub(crate) of_map_mode: Option<unsafe extern "C" fn(u32) -> u32>,
    pub(crate) __kabi_reserved1: u64,
}
layout!(regulator_desc, 328, name: 0, supply_name: 8, of_match: 16, of_match_full_name: 24,
    regulators_node: 32, of_parse_cb: 40, init_cb: 48, id: 56, continuous_voltage_range: 60,
    n_voltages: 64, n_current_limits: 68, ops: 72, irq: 80, type_: 84, owner: 88,
    min_uV: 96, uV_step: 100, linear_min_sel: 104, fixed_uV: 108, ramp_delay: 112,
    min_dropout_uV: 116, linear_ranges: 120, linear_range_selectors_bitfield: 128,
    n_linear_ranges: 136, volt_table: 144, curr_table: 152, vsel_range_reg: 160,
    vsel_range_mask: 164, range_applied_by_vsel: 168, vsel_reg: 172, vsel_mask: 176,
    vsel_step: 180, csel_reg: 184, csel_mask: 188, apply_reg: 192, apply_bit: 196,
    enable_reg: 200, enable_mask: 204, enable_val: 208, disable_val: 212,
    enable_is_inverted: 216, bypass_reg: 220, bypass_mask: 224, bypass_val_on: 228,
    bypass_val_off: 232, active_discharge_on: 236, active_discharge_off: 240,
    active_discharge_mask: 244, active_discharge_reg: 248, soft_start_reg: 252,
    soft_start_mask: 256, soft_start_val_on: 260, pull_down_reg: 264, pull_down_mask: 268,
    pull_down_val_on: 272, ramp_reg: 276, ramp_mask: 280, ramp_delay_table: 288,
    n_ramp_values: 296, enable_time: 300, off_on_delay: 304, poll_enabled_time: 308,
    of_map_mode: 312, __kabi_reserved1: 320,);

#[repr(C)]
pub(crate) struct regulator_ops {
    pub(crate) list_voltage: Option<unsafe extern "C" fn(*mut b::regulator_dev, u32) -> i32>,
    pub(crate) set_voltage:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, i32, i32, *mut u32) -> i32>,
    pub(crate) map_voltage: Option<unsafe extern "C" fn(*mut b::regulator_dev, i32, i32) -> i32>,
    pub(crate) set_voltage_sel: Option<unsafe extern "C" fn(*mut b::regulator_dev, u32) -> i32>,
    pub(crate) get_voltage: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) get_voltage_sel: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) set_current_limit:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, i32, i32) -> i32>,
    pub(crate) get_current_limit: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) set_input_current_limit:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, i32) -> i32>,
    pub(crate) set_over_current_protection:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, i32, i32, bool) -> i32>,
    pub(crate) set_over_voltage_protection:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, i32, i32, bool) -> i32>,
    pub(crate) set_under_voltage_protection:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, i32, i32, bool) -> i32>,
    pub(crate) set_thermal_protection:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, i32, i32, bool) -> i32>,
    pub(crate) set_active_discharge:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, bool) -> i32>,
    pub(crate) enable: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) disable: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) is_enabled: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) set_mode: Option<unsafe extern "C" fn(*mut b::regulator_dev, u32) -> i32>,
    pub(crate) get_mode: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> u32>,
    pub(crate) get_error_flags:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, *mut u32) -> i32>,
    pub(crate) enable_time: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) set_ramp_delay: Option<unsafe extern "C" fn(*mut b::regulator_dev, i32) -> i32>,
    pub(crate) set_voltage_time:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, i32, i32) -> i32>,
    pub(crate) set_voltage_time_sel:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, u32, u32) -> i32>,
    pub(crate) set_soft_start: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) get_status: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) get_optimum_mode:
        Option<unsafe extern "C" fn(*mut b::regulator_dev, i32, i32, i32) -> u32>,
    pub(crate) set_load: Option<unsafe extern "C" fn(*mut b::regulator_dev, i32) -> i32>,
    pub(crate) set_bypass: Option<unsafe extern "C" fn(*mut b::regulator_dev, bool) -> i32>,
    pub(crate) get_bypass: Option<unsafe extern "C" fn(*mut b::regulator_dev, *mut bool) -> i32>,
    pub(crate) set_suspend_voltage: Option<unsafe extern "C" fn(*mut b::regulator_dev, i32) -> i32>,
    pub(crate) set_suspend_enable: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) set_suspend_disable: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) set_suspend_mode: Option<unsafe extern "C" fn(*mut b::regulator_dev, u32) -> i32>,
    pub(crate) resume: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) set_pull_down: Option<unsafe extern "C" fn(*mut b::regulator_dev) -> i32>,
    pub(crate) __kabi_reserved1: u64,
}
layout!(regulator_ops, 296, list_voltage: 0, set_voltage: 8, map_voltage: 16,
    set_voltage_sel: 24, get_voltage: 32, get_voltage_sel: 40, set_current_limit: 48,
    get_current_limit: 56, set_input_current_limit: 64, set_over_current_protection: 72,
    set_over_voltage_protection: 80, set_under_voltage_protection: 88, set_thermal_protection: 96,
    set_active_discharge: 104, enable: 112, disable: 120, is_enabled: 128,
    set_mode: 136, get_mode: 144, get_error_flags: 152, enable_time: 160,
    set_ramp_delay: 168, set_voltage_time: 176, set_voltage_time_sel: 184,
    set_soft_start: 192, get_status: 200, get_optimum_mode: 208, set_load: 216,
    set_bypass: 224, get_bypass: 232, set_suspend_voltage: 240, set_suspend_enable: 248,
    set_suspend_disable: 256, set_suspend_mode: 264, resume: 272, set_pull_down: 280,
    __kabi_reserved1: 288,);

#[repr(C)]
pub(crate) struct regulator_config {
    pub(crate) dev: *mut b::device,
    pub(crate) init_data: *const regulator_init_data,
    pub(crate) driver_data: *mut c_void,
    pub(crate) of_node: *mut b::device_node,
    pub(crate) regmap: *mut b::regmap,
    pub(crate) ena_gpiod: *mut b::gpio_desc,
}
layout!(regulator_config, 48, dev: 0, init_data: 8, driver_data: 16, of_node: 24,
    regmap: 32, ena_gpiod: 40,);

#[repr(C)]
pub(crate) struct linear_range {
    pub(crate) min: u32,
    pub(crate) min_sel: u32,
    pub(crate) max_sel: u32,
    pub(crate) step: u32,
}
layout!(linear_range, 16, min: 0, min_sel: 4, max_sel: 8, step: 12,);

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn devm_regulator_register(
        dev: *mut b::device,
        regulator_desc: *const regulator_desc,
        config: *const regulator_config,
    ) -> *mut b::regulator_dev;
    pub(crate) fn rdev_get_drvdata(rdev: *mut b::regulator_dev) -> *mut c_void;
    pub(crate) fn rdev_get_id(rdev: *mut b::regulator_dev) -> i32;
}

impl Borrowed<'_, b::regulator> {
    pub(crate) fn voltage_uv(&self) -> i32 {
        unsafe { b::regulator_get_voltage(self.ptr()) }
    }

    pub(crate) fn set_voltage_uv(&self, min: i32, max: i32) -> i32 {
        unsafe { b::regulator_set_voltage(self.ptr(), min, max) }
    }
}
