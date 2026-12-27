// SPDX-License-Identifier: GPL-2.0-only
//! One addressable Rust function per distinct callback type per table.
//! The assignment in the closure checks every field without running a stub.
#![allow(improper_ctypes_definitions)]
use super::kmi::{
    clk::*, i2c::*, input::*, power_supply::*, regulator::*, rtc::*, spi::*, thermal::*, wdt::*,
};
use core::ffi::{c_char, c_void};
use kernel::bindings::{
    self as b, file_operations, irqaction, platform_driver, timer_list, work_struct,
};

macro_rules! probe {
    ($name:ident, $table:ident, [$($field:ident),+], ($($arg:ty),*) -> $ret:ty) => {
        #[unsafe(no_mangle)]
        unsafe extern "C" fn $name($(_: $arg),*) -> $ret {
            // Only integer, pointer, irqreturn_t and unit returns.
            unsafe { core::mem::zeroed() }
        }
        const _: fn(&mut $table) = |t| { $(t.$field = Some($name);)+ };
    };
}

#[allow(non_camel_case_types)]
struct clk_provider {
    get: Option<ProviderGet>,
}
probe!(kmi_clk_ops_prepare, clk_ops, [prepare, is_prepared, enable, is_enabled, save_context, get_phase, init], (*mut clk_hw) -> i32);
probe!(kmi_clk_ops_unprepare, clk_ops, [unprepare, unprepare_unused, disable, disable_unused, restore_context, terminate], (*mut clk_hw) -> ());
probe!(kmi_clk_ops_recalc_rate, clk_ops, [recalc_rate, recalc_accuracy], (*mut clk_hw, usize) -> usize);
probe!(kmi_clk_ops_round_rate, clk_ops, [round_rate], (*mut clk_hw, usize, *mut usize) -> isize);
probe!(kmi_clk_ops_determine_rate, clk_ops, [determine_rate], (*mut clk_hw, *mut clk_rate_request) -> i32);
probe!(kmi_clk_ops_set_parent, clk_ops, [set_parent], (*mut clk_hw, u8) -> i32);
probe!(kmi_clk_ops_get_parent, clk_ops, [get_parent], (*mut clk_hw) -> u8);
probe!(kmi_clk_ops_set_rate, clk_ops, [set_rate, pre_rate_change, post_rate_change], (*mut clk_hw, usize, usize) -> i32);
probe!(kmi_clk_ops_set_rate_and_parent, clk_ops, [set_rate_and_parent], (*mut clk_hw, usize, usize, u8) -> i32);
probe!(kmi_clk_ops_set_phase, clk_ops, [set_phase], (*mut clk_hw, i32) -> i32);
probe!(kmi_clk_ops_get_duty_cycle, clk_ops, [get_duty_cycle, set_duty_cycle], (*mut clk_hw, *mut clk_duty) -> i32);
probe!(kmi_clk_ops_debug_init, clk_ops, [debug_init], (*mut clk_hw, *mut b::dentry) -> ());
probe!(kmi_file_operations_read, file_operations, [read], (*mut b::file, *mut c_char, usize, *mut i64) -> isize);
probe!(kmi_file_operations_write, file_operations, [write], (*mut b::file, *const c_char, usize, *mut i64) -> isize);
probe!(kmi_file_operations_poll, file_operations, [poll], (*mut b::file, *mut b::poll_table_struct) -> u32);
probe!(kmi_file_operations_unlocked_ioctl, file_operations, [unlocked_ioctl, compat_ioctl], (*mut b::file, u32, usize) -> isize);
probe!(kmi_file_operations_open, file_operations, [open, release], (*mut b::inode, *mut b::file) -> i32);
probe!(kmi_i2c_algorithm_xfer, i2c_algorithm, [xfer, xfer_atomic], (*mut i2c_adapter, *mut i2c_msg, i32) -> i32);
probe!(kmi_i2c_algorithm_smbus_xfer, i2c_algorithm, [smbus_xfer, smbus_xfer_atomic], (*mut i2c_adapter, u16, u16, c_char, u8, i32, *mut i2c_smbus_data) -> i32);
probe!(kmi_i2c_algorithm_functionality, i2c_algorithm, [functionality], (*mut i2c_adapter) -> u32);
probe!(kmi_i2c_driver_probe, i2c_driver, [probe], (*mut i2c_client) -> i32);
probe!(kmi_i2c_driver_remove, i2c_driver, [remove, shutdown], (*mut i2c_client) -> ());
probe!(kmi_i2c_driver_alert, i2c_driver, [alert], (*mut i2c_client, i2c_alert_protocol, u32) -> ());
probe!(kmi_i2c_driver_command, i2c_driver, [command], (*mut i2c_client, u32, *mut c_void) -> i32);
probe!(kmi_i2c_driver_detect, i2c_driver, [detect], (*mut i2c_client, *mut i2c_board_info) -> i32);
probe!(kmi_input_dev_setkeycode, input_dev, [setkeycode], (*mut input_dev, *const input_keymap_entry, *mut u32) -> i32);
probe!(kmi_input_dev_getkeycode, input_dev, [getkeycode], (*mut input_dev, *mut input_keymap_entry) -> i32);
probe!(kmi_input_dev_open, input_dev, [open], (*mut input_dev) -> i32);
probe!(kmi_input_dev_close, input_dev, [close], (*mut input_dev) -> ());
probe!(kmi_input_dev_flush, input_dev, [flush], (*mut input_dev, *mut b::file) -> i32);
probe!(kmi_input_dev_event, input_dev, [event], (*mut input_dev, u32, u32, i32) -> i32);
probe!(kmi_irqaction_handler, irqaction, [handler, thread_fn], (i32, *mut c_void) -> b::irqreturn);
probe!(kmi_platform_driver_probe, platform_driver, [probe], (*mut b::platform_device) -> i32);
probe!(kmi_platform_driver_remove, platform_driver, [remove], (*mut b::platform_device) -> ());
probe!(kmi_power_supply_desc_get_property, power_supply_desc, [get_property], (*mut power_supply, power_supply_property, *mut power_supply_propval) -> i32);
probe!(kmi_power_supply_desc_set_property, power_supply_desc, [set_property], (*mut power_supply, power_supply_property, *const power_supply_propval) -> i32);
probe!(kmi_power_supply_desc_property_is_writeable, power_supply_desc, [property_is_writeable], (*mut power_supply, power_supply_property) -> i32);
probe!(kmi_power_supply_desc_external_power_changed, power_supply_desc, [external_power_changed], (*mut power_supply) -> ());
probe!(kmi_regulator_desc_of_parse_cb, regulator_desc, [of_parse_cb], (*mut b::device_node, *const regulator_desc, *mut regulator_config) -> i32);
probe!(kmi_regulator_desc_init_cb, regulator_desc, [init_cb], (*mut b::regulator_dev, *mut regulator_config) -> i32);
probe!(kmi_regulator_desc_of_map_mode, regulator_desc, [of_map_mode], (u32) -> u32);
probe!(kmi_regulator_ops_list_voltage, regulator_ops, [list_voltage, set_voltage_sel, set_mode, set_suspend_mode], (*mut b::regulator_dev, u32) -> i32);
probe!(kmi_regulator_ops_set_voltage, regulator_ops, [set_voltage], (*mut b::regulator_dev, i32, i32, *mut u32) -> i32);
probe!(kmi_regulator_ops_map_voltage, regulator_ops, [map_voltage, set_current_limit, set_voltage_time], (*mut b::regulator_dev, i32, i32) -> i32);
probe!(kmi_regulator_ops_get_voltage, regulator_ops, [get_voltage, get_voltage_sel, get_current_limit, enable, disable, is_enabled, enable_time, set_soft_start, get_status, set_suspend_enable, set_suspend_disable, resume, set_pull_down], (*mut b::regulator_dev) -> i32);
probe!(kmi_regulator_ops_set_input_current_limit, regulator_ops, [set_input_current_limit, set_ramp_delay, set_load, set_suspend_voltage], (*mut b::regulator_dev, i32) -> i32);
probe!(kmi_regulator_ops_set_over_current_protection, regulator_ops, [set_over_current_protection, set_over_voltage_protection, set_under_voltage_protection, set_thermal_protection], (*mut b::regulator_dev, i32, i32, bool) -> i32);
probe!(kmi_regulator_ops_set_active_discharge, regulator_ops, [set_active_discharge, set_bypass], (*mut b::regulator_dev, bool) -> i32);
probe!(kmi_regulator_ops_get_mode, regulator_ops, [get_mode], (*mut b::regulator_dev) -> u32);
probe!(kmi_regulator_ops_get_error_flags, regulator_ops, [get_error_flags], (*mut b::regulator_dev, *mut u32) -> i32);
probe!(kmi_regulator_ops_set_voltage_time_sel, regulator_ops, [set_voltage_time_sel], (*mut b::regulator_dev, u32, u32) -> i32);
probe!(kmi_regulator_ops_get_optimum_mode, regulator_ops, [get_optimum_mode], (*mut b::regulator_dev, i32, i32, i32) -> u32);
probe!(kmi_regulator_ops_get_bypass, regulator_ops, [get_bypass], (*mut b::regulator_dev, *mut bool) -> i32);
probe!(kmi_rtc_class_ops_ioctl, rtc_class_ops, [ioctl], (*mut b::device, u32, usize) -> i32);
probe!(kmi_rtc_class_ops_read_time, rtc_class_ops, [read_time, set_time], (*mut b::device, *mut rtc_time) -> i32);
probe!(kmi_rtc_class_ops_read_alarm, rtc_class_ops, [read_alarm, set_alarm], (*mut b::device, *mut rtc_wkalrm) -> i32);
probe!(kmi_rtc_class_ops_proc, rtc_class_ops, [proc], (*mut b::device, *mut b::seq_file) -> i32);
probe!(kmi_rtc_class_ops_alarm_irq_enable, rtc_class_ops, [alarm_irq_enable], (*mut b::device, u32) -> i32);
probe!(kmi_rtc_class_ops_read_offset, rtc_class_ops, [read_offset], (*mut b::device, *mut isize) -> i32);
probe!(kmi_rtc_class_ops_set_offset, rtc_class_ops, [set_offset], (*mut b::device, isize) -> i32);
probe!(kmi_rtc_class_ops_param_get, rtc_class_ops, [param_get, param_set], (*mut b::device, *mut rtc_param) -> i32);
probe!(kmi_rtc_timer_func, rtc_timer, [func], (*mut rtc_device) -> ());
probe!(kmi_spi_driver_probe, spi_driver, [probe], (*mut spi_device) -> i32);
probe!(kmi_spi_driver_remove, spi_driver, [remove, shutdown], (*mut spi_device) -> ());
probe!(kmi_spi_message_complete, spi_message, [complete], (*mut c_void) -> ());
probe!(kmi_thermal_cooling_device_ops_get_max_state, thermal_cooling_device_ops, [get_max_state, get_cur_state], (*mut thermal_cooling_device, *mut usize) -> i32);
probe!(kmi_thermal_cooling_device_ops_set_cur_state, thermal_cooling_device_ops, [set_cur_state], (*mut thermal_cooling_device, usize) -> i32);
probe!(kmi_thermal_cooling_device_ops_get_requested_power, thermal_cooling_device_ops, [get_requested_power], (*mut thermal_cooling_device, *mut u32) -> i32);
probe!(kmi_thermal_cooling_device_ops_state2power, thermal_cooling_device_ops, [state2power], (*mut thermal_cooling_device, usize, *mut u32) -> i32);
probe!(kmi_thermal_cooling_device_ops_power2state, thermal_cooling_device_ops, [power2state], (*mut thermal_cooling_device, u32, *mut usize) -> i32);
probe!(kmi_timer_list_function, timer_list, [function], (*mut b::timer_list) -> ());
probe!(kmi_watchdog_ops_start, watchdog_ops, [start, stop, ping], (*mut watchdog_device) -> i32);
probe!(kmi_watchdog_ops_status, watchdog_ops, [status, get_timeleft], (*mut watchdog_device) -> u32);
probe!(kmi_watchdog_ops_set_timeout, watchdog_ops, [set_timeout, set_pretimeout], (*mut watchdog_device, u32) -> i32);
probe!(kmi_watchdog_ops_restart, watchdog_ops, [restart], (*mut watchdog_device, usize, *mut c_void) -> i32);
probe!(kmi_watchdog_ops_ioctl, watchdog_ops, [ioctl], (*mut watchdog_device, u32, usize) -> isize);
probe!(kmi_work_struct_func, work_struct, [func], (*mut b::work_struct) -> ());
probe!(kmi_clk_provider_get, clk_provider, [get], (*mut b::of_phandle_args, *mut c_void) -> *mut clk_hw);

use super::kmi::proc::proc_ops;
use kernel::bindings::{cpufreq_driver, em_data_callback};
probe!(kmi_proc_ops_proc_open, proc_ops, [proc_open, proc_release], (*mut b::inode, *mut b::file) -> i32);
probe!(kmi_proc_ops_proc_read, proc_ops, [proc_read], (*mut b::file, *mut c_char, usize, *mut i64) -> isize);
probe!(kmi_proc_ops_proc_write, proc_ops, [proc_write], (*mut b::file, *const c_char, usize, *mut i64) -> isize);
probe!(kmi_proc_ops_proc_lseek, proc_ops, [proc_lseek], (*mut b::file, i64, i32) -> i64);
probe!(kmi_em_data_callback_active_power, em_data_callback, [active_power], (*mut b::device, *mut usize, *mut usize) -> i32);
probe!(kmi_cpufreq_driver_register_em, cpufreq_driver, [register_em], (*mut b::cpufreq_policy) -> ());

use super::kmi::{input_ff::ff_effect, led};
probe!(kmi_ff_device_upload, ff_device, [upload], (*mut input_dev, *mut ff_effect, *mut ff_effect) -> i32);
probe!(kmi_ff_device_erase, ff_device, [erase], (*mut input_dev, i32) -> i32);
probe!(kmi_ff_device_playback, ff_device, [playback], (*mut input_dev, i32, i32) -> i32);
probe!(kmi_ff_device_set_gain, ff_device, [set_gain, set_autocenter], (*mut input_dev, u16) -> ());
probe!(kmi_ff_device_destroy, ff_device, [destroy], (*mut ff_device) -> ());

// Exercise the same enum-preserving adapters as the PMU. A direct assignment
// of a bindgen c_uint callback would produce a different kCFI type ID.
#[unsafe(no_mangle)]
unsafe extern "C" fn kmi_led_classdev_brightness_set(
    _: *mut b::led_classdev,
    _: led::led_brightness,
) {
}
#[unsafe(no_mangle)]
unsafe extern "C" fn kmi_led_classdev_brightness_set_blocking(
    _: *mut b::led_classdev,
    _: led::led_brightness,
) -> i32 {
    0
}
const _: fn(&mut b::led_classdev) = |dev| unsafe {
    led::set_callback(dev, kmi_led_classdev_brightness_set);
    led::set_blocking_callback(dev, kmi_led_classdev_brightness_set_blocking);
};

use super::kmi::typec::*;
probe!(kmi_typec_operations_try_role, typec_operations, [try_role], (*mut typec_port, i32) -> i32);
probe!(kmi_typec_operations_dr_set, typec_operations, [dr_set], (*mut typec_port, typec_data_role) -> i32);
probe!(kmi_typec_operations_pr_set, typec_operations, [pr_set, vconn_set], (*mut typec_port, typec_role) -> i32);
probe!(kmi_typec_operations_port_type_set, typec_operations, [port_type_set], (*mut typec_port, typec_port_type) -> i32);
probe!(kmi_typec_operations_pd_get, typec_operations, [pd_get], (*mut typec_port) -> *mut *mut usb_power_delivery);
probe!(kmi_typec_operations_pd_set, typec_operations, [pd_set], (*mut typec_port, *mut usb_power_delivery) -> i32);
probe!(kmi_typec_operations_default_usb_mode_set, typec_operations, [default_usb_mode_set, enter_usb_mode], (*mut typec_port, usb_mode) -> i32);
probe!(kmi_typec_partner_desc_attach, typec_partner_desc, [attach, deattach], (*mut typec_partner, *mut b::device) -> ());
