// SPDX-License-Identifier: GPL-2.0-only
use super::ffi::Borrowed;
use core::ffi::{c_char, c_void};
use kernel::bindings as b;

opaque!(power_supply, 1280);

// kCFI encodes this enum's C tag in the get/set/writeable callbacks.
#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum power_supply_property {
    POWER_SUPPLY_PROP_STATUS = 0,
    POWER_SUPPLY_PROP_CHARGE_TYPE = 1,
    POWER_SUPPLY_PROP_CHARGE_TYPES = 2,
    POWER_SUPPLY_PROP_HEALTH = 3,
    POWER_SUPPLY_PROP_PRESENT = 4,
    POWER_SUPPLY_PROP_ONLINE = 5,
    POWER_SUPPLY_PROP_AUTHENTIC = 6,
    POWER_SUPPLY_PROP_TECHNOLOGY = 7,
    POWER_SUPPLY_PROP_CYCLE_COUNT = 8,
    POWER_SUPPLY_PROP_VOLTAGE_MAX = 9,
    POWER_SUPPLY_PROP_VOLTAGE_MIN = 10,
    POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN = 11,
    POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN = 12,
    POWER_SUPPLY_PROP_VOLTAGE_NOW = 13,
    POWER_SUPPLY_PROP_VOLTAGE_AVG = 14,
    POWER_SUPPLY_PROP_VOLTAGE_OCV = 15,
    POWER_SUPPLY_PROP_VOLTAGE_BOOT = 16,
    POWER_SUPPLY_PROP_CURRENT_MAX = 17,
    POWER_SUPPLY_PROP_CURRENT_NOW = 18,
    POWER_SUPPLY_PROP_CURRENT_AVG = 19,
    POWER_SUPPLY_PROP_CURRENT_BOOT = 20,
    POWER_SUPPLY_PROP_POWER_NOW = 21,
    POWER_SUPPLY_PROP_POWER_AVG = 22,
    POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN = 23,
    POWER_SUPPLY_PROP_CHARGE_EMPTY_DESIGN = 24,
    POWER_SUPPLY_PROP_CHARGE_FULL = 25,
    POWER_SUPPLY_PROP_CHARGE_EMPTY = 26,
    POWER_SUPPLY_PROP_CHARGE_NOW = 27,
    POWER_SUPPLY_PROP_CHARGE_AVG = 28,
    POWER_SUPPLY_PROP_CHARGE_COUNTER = 29,
    POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT = 30,
    POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX = 31,
    POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE = 32,
    POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX = 33,
    POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT = 34,
    POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX = 35,
    POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD = 36,
    POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD = 37,
    POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR = 38,
    POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT = 39,
    POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT = 40,
    POWER_SUPPLY_PROP_INPUT_POWER_LIMIT = 41,
    POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN = 42,
    POWER_SUPPLY_PROP_ENERGY_EMPTY_DESIGN = 43,
    POWER_SUPPLY_PROP_ENERGY_FULL = 44,
    POWER_SUPPLY_PROP_ENERGY_EMPTY = 45,
    POWER_SUPPLY_PROP_ENERGY_NOW = 46,
    POWER_SUPPLY_PROP_ENERGY_AVG = 47,
    POWER_SUPPLY_PROP_CAPACITY = 48,
    POWER_SUPPLY_PROP_CAPACITY_ALERT_MIN = 49,
    POWER_SUPPLY_PROP_CAPACITY_ALERT_MAX = 50,
    POWER_SUPPLY_PROP_CAPACITY_ERROR_MARGIN = 51,
    POWER_SUPPLY_PROP_CAPACITY_LEVEL = 52,
    POWER_SUPPLY_PROP_TEMP = 53,
    POWER_SUPPLY_PROP_TEMP_MAX = 54,
    POWER_SUPPLY_PROP_TEMP_MIN = 55,
    POWER_SUPPLY_PROP_TEMP_ALERT_MIN = 56,
    POWER_SUPPLY_PROP_TEMP_ALERT_MAX = 57,
    POWER_SUPPLY_PROP_TEMP_AMBIENT = 58,
    POWER_SUPPLY_PROP_TEMP_AMBIENT_ALERT_MIN = 59,
    POWER_SUPPLY_PROP_TEMP_AMBIENT_ALERT_MAX = 60,
    POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW = 61,
    POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG = 62,
    POWER_SUPPLY_PROP_TIME_TO_FULL_NOW = 63,
    POWER_SUPPLY_PROP_TIME_TO_FULL_AVG = 64,
    POWER_SUPPLY_PROP_TYPE = 65,
    POWER_SUPPLY_PROP_USB_TYPE = 66,
    POWER_SUPPLY_PROP_SCOPE = 67,
    POWER_SUPPLY_PROP_PRECHARGE_CURRENT = 68,
    POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT = 69,
    POWER_SUPPLY_PROP_CALIBRATE = 70,
    POWER_SUPPLY_PROP_MANUFACTURE_YEAR = 71,
    POWER_SUPPLY_PROP_MANUFACTURE_MONTH = 72,
    POWER_SUPPLY_PROP_MANUFACTURE_DAY = 73,
    POWER_SUPPLY_PROP_INTERNAL_RESISTANCE = 74,
    POWER_SUPPLY_PROP_STATE_OF_HEALTH = 75,
    POWER_SUPPLY_PROP_MODEL_NAME = 76,
    POWER_SUPPLY_PROP_MANUFACTURER = 77,
    POWER_SUPPLY_PROP_SERIAL_NUMBER = 78,
}
pub(crate) use power_supply_property::*;
const _: () = assert!(core::mem::size_of::<power_supply_property>() == 4);
pub(crate) type power_supply_type = u32;
pub(crate) const POWER_SUPPLY_TYPE_UNKNOWN: power_supply_type = 0;
pub(crate) const POWER_SUPPLY_TYPE_BATTERY: power_supply_type = 1;
pub(crate) const POWER_SUPPLY_TYPE_UPS: power_supply_type = 2;
pub(crate) const POWER_SUPPLY_TYPE_MAINS: power_supply_type = 3;
pub(crate) const POWER_SUPPLY_TYPE_USB: power_supply_type = 4;
pub(crate) const POWER_SUPPLY_TYPE_USB_DCP: power_supply_type = 5;
pub(crate) const POWER_SUPPLY_TYPE_USB_CDP: power_supply_type = 6;
pub(crate) const POWER_SUPPLY_TYPE_USB_ACA: power_supply_type = 7;
pub(crate) const POWER_SUPPLY_TYPE_USB_TYPE_C: power_supply_type = 8;
pub(crate) const POWER_SUPPLY_TYPE_USB_PD: power_supply_type = 9;
pub(crate) const POWER_SUPPLY_TYPE_USB_PD_DRP: power_supply_type = 10;
pub(crate) const POWER_SUPPLY_TYPE_APPLE_BRICK_ID: power_supply_type = 11;
pub(crate) const POWER_SUPPLY_TYPE_WIRELESS: power_supply_type = 12;
#[repr(C)]
pub(crate) struct power_supply_desc {
    pub(crate) name: *const c_char,
    pub(crate) type_: power_supply_type,
    pub(crate) charge_behaviours: u8,
    pub(crate) charge_types: u32,
    pub(crate) usb_types: u32,
    pub(crate) properties: *const power_supply_property,
    pub(crate) num_properties: usize,
    pub(crate) get_property: Option<
        unsafe extern "C" fn(
            *mut power_supply,
            power_supply_property,
            *mut power_supply_propval,
        ) -> i32,
    >,
    pub(crate) set_property: Option<
        unsafe extern "C" fn(
            *mut power_supply,
            power_supply_property,
            *const power_supply_propval,
        ) -> i32,
    >,
    pub(crate) property_is_writeable:
        Option<unsafe extern "C" fn(*mut power_supply, power_supply_property) -> i32>,
    pub(crate) external_power_changed: Option<unsafe extern "C" fn(*mut power_supply)>,
    pub(crate) no_thermal: bool,
    pub(crate) use_for_apm: i32,
    pub(crate) __kabi_reserved1: u64,
}
layout!(power_supply_desc, 88, name: 0, type_: 8, charge_behaviours: 12,
    charge_types: 16, usb_types: 20, properties: 24, num_properties: 32,
    get_property: 40, set_property: 48, property_is_writeable: 56, external_power_changed: 64,
    no_thermal: 72, use_for_apm: 76, __kabi_reserved1: 80,);

#[repr(C)]
pub(crate) struct power_supply_config {
    pub(crate) fwnode: *mut b::fwnode_handle,
    pub(crate) drv_data: *mut c_void,
    pub(crate) attr_grp: *mut *const b::attribute_group,
    pub(crate) supplied_to: *mut *mut c_char,
    pub(crate) num_supplicants: usize,
    pub(crate) no_wakeup_source: bool,
    pub(crate) __kabi_reserved1: u64,
}
layout!(power_supply_config, 56, fwnode: 0, drv_data: 8, attr_grp: 16, supplied_to: 24,
    num_supplicants: 32, no_wakeup_source: 40, __kabi_reserved1: 48,);

#[repr(C)]
pub(crate) union power_supply_propval {
    pub(crate) intval: i32,
    pub(crate) strval: *const c_char,
}
layout!(power_supply_propval, 8, intval: 0, strval: 0,);

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn devm_power_supply_register(
        parent: *mut b::device,
        desc: *const power_supply_desc,
        cfg: *const power_supply_config,
    ) -> *mut power_supply;
    pub(crate) fn power_supply_get_drvdata(psy: *mut power_supply) -> *mut c_void;
    pub(crate) fn power_supply_changed(psy: *mut power_supply);
    pub(crate) fn power_supply_get_by_name(name: *const c_char) -> *mut power_supply;
    pub(crate) fn power_supply_put(psy: *mut power_supply);
    pub(crate) fn power_supply_get_property(
        psy: *mut power_supply,
        psp: power_supply_property,
        val: *mut power_supply_propval,
    ) -> i32;
    pub(crate) fn power_supply_set_property(
        psy: *mut power_supply,
        psp: power_supply_property,
        val: *const power_supply_propval,
    ) -> i32;
}

impl Borrowed<'_, power_supply> {
    pub(crate) fn changed(&self) {
        unsafe { power_supply_changed(self.ptr()) }
    }
}
