// SPDX-License-Identifier: GPL-2.0-only
use crate::kmi::i2c::i2c_client;
use crate::kmi::power_supply::power_supply;
use kernel::bindings as b;

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn of_find_i2c_device_by_node(node: *mut b::device_node) -> *mut i2c_client;
    pub(crate) fn power_supply_reg_notifier(nb: *mut b::notifier_block) -> i32;
    pub(crate) fn power_supply_unreg_notifier(nb: *mut b::notifier_block);
    pub(crate) fn power_supply_get_by_name(name: *const core::ffi::c_char) -> *mut power_supply;
    pub(crate) fn power_supply_put(psy: *mut power_supply);
    pub(crate) fn power_supply_get_property(
        psy: *mut power_supply,
        property: crate::kmi::power_supply::power_supply_property,
        value: *mut crate::kmi::power_supply::power_supply_propval,
    ) -> i32;
}
