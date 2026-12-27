// SPDX-License-Identifier: GPL-2.0-only
//! USB Type-C class and role switch ABI.
use core::ffi::c_void;
use kernel::bindings as b;

opaque!(typec_port, 1160);
opaque!(typec_partner, 1032);
opaque!(usb_power_delivery, 936);

// The enum tags, including typec_data_role, participate in Clang kCFI.
// A bindgen integer alias would have the right width but the wrong tag.
#[repr(C)]
pub(crate) enum typec_data_role {
    TYPEC_DEVICE = 0,
    TYPEC_HOST = 1,
}
#[repr(C)]
pub(crate) enum typec_role {
    TYPEC_SINK = 0,
    TYPEC_SOURCE = 1,
}
#[repr(C)]
pub(crate) enum typec_port_type {
    TYPEC_PORT_SRC = 0,
    TYPEC_PORT_SNK = 1,
    TYPEC_PORT_DRP = 2,
}
#[repr(C)]
pub(crate) enum usb_mode {
    USB_MODE_NONE = 0,
    USB_MODE_USB2 = 1,
    USB_MODE_USB3 = 2,
    USB_MODE_USB4 = 3,
}

#[repr(C)]
pub(crate) struct typec_operations {
    pub(crate) try_role: Option<unsafe extern "C" fn(*mut typec_port, i32) -> i32>,
    pub(crate) dr_set: Option<unsafe extern "C" fn(*mut typec_port, typec_data_role) -> i32>,
    pub(crate) pr_set: Option<unsafe extern "C" fn(*mut typec_port, typec_role) -> i32>,
    pub(crate) vconn_set: Option<unsafe extern "C" fn(*mut typec_port, typec_role) -> i32>,
    pub(crate) port_type_set: Option<unsafe extern "C" fn(*mut typec_port, typec_port_type) -> i32>,
    pub(crate) pd_get:
        Option<unsafe extern "C" fn(*mut typec_port) -> *mut *mut usb_power_delivery>,
    pub(crate) pd_set:
        Option<unsafe extern "C" fn(*mut typec_port, *mut usb_power_delivery) -> i32>,
    pub(crate) default_usb_mode_set: Option<unsafe extern "C" fn(*mut typec_port, usb_mode) -> i32>,
    pub(crate) enter_usb_mode: Option<unsafe extern "C" fn(*mut typec_port, usb_mode) -> i32>,
    pub(crate) __kabi_reserved1: u64,
    pub(crate) __kabi_reserved2: u64,
}
layout!(typec_operations, 88, try_role: 0, dr_set: 8, pr_set: 16, vconn_set: 24,
    port_type_set: 32, pd_get: 40, pd_set: 48, default_usb_mode_set: 56,
    enter_usb_mode: 64, __kabi_reserved1: 72, __kabi_reserved2: 80);

// Android 17 arm64 typec.h. First bit of the two C bitfields below is
// orientation_aware / usb_pd respectively. Offsets checked with pahole -F btf.
#[repr(C)]
pub(crate) struct typec_capability {
    pub(crate) type_: u32,
    pub(crate) data: u32,
    pub(crate) revision: u16,
    pub(crate) pd_revision: u16,
    pub(crate) svdm_version: u32,
    pub(crate) prefer_role: i32,
    pub(crate) accessory: [u32; 3],
    pub(crate) orientation_aware: u8,
    pub(crate) usb_capability: u8,
    pub(crate) no_mode_control: bool,
    pub(crate) fwnode: *mut b::fwnode_handle,
    pub(crate) driver_data: *mut c_void,
    pub(crate) pd: *mut c_void,
    pub(crate) ops: *const typec_operations,
    pub(crate) __kabi_reserved1: u64,
    pub(crate) __kabi_reserved2: u64,
}
#[repr(C)]
pub(crate) struct typec_partner_desc {
    pub(crate) usb_pd: u32,
    pub(crate) accessory: u32,
    pub(crate) identity: *mut c_void,
    pub(crate) pd_revision: u16,
    pub(crate) usb_capability: u8,
    pub(crate) attach: Option<unsafe extern "C" fn(*mut typec_partner, *mut b::device)>,
    pub(crate) deattach: Option<unsafe extern "C" fn(*mut typec_partner, *mut b::device)>,
}
layout!(typec_capability, 88, type_: 0, data: 4, revision: 8, pd_revision: 10, svdm_version: 12,
    prefer_role: 16, accessory: 20, orientation_aware: 32, usb_capability: 33, no_mode_control: 34,
    fwnode: 40, driver_data: 48, pd: 56, ops: 64, __kabi_reserved1: 72, __kabi_reserved2: 80);
layout!(typec_partner_desc, 40, usb_pd: 0, accessory: 4, identity: 8, pd_revision: 16, usb_capability: 18, attach: 24, deattach: 32);

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn typec_register_port(
        parent: *mut b::device,
        cap: *const typec_capability,
    ) -> *mut typec_port;
    pub(crate) fn typec_unregister_port(port: *mut typec_port);
    pub(crate) fn typec_register_partner(
        port: *mut typec_port,
        desc: *mut typec_partner_desc,
    ) -> *mut typec_partner;
    pub(crate) fn typec_unregister_partner(partner: *mut typec_partner);
    pub(crate) fn typec_set_orientation(port: *mut typec_port, orientation: u32) -> i32;
    pub(crate) fn typec_set_mode(port: *mut typec_port, mode: i32) -> i32;
    pub(crate) fn typec_set_data_role(port: *mut typec_port, role: u32);
    pub(crate) fn typec_set_pwr_role(port: *mut typec_port, role: u32);
    pub(crate) fn typec_set_vconn_role(port: *mut typec_port, role: u32);
    pub(crate) fn typec_set_pwr_opmode(port: *mut typec_port, mode: u32);
    pub(crate) fn fwnode_usb_role_switch_get(node: *mut b::fwnode_handle) -> *mut c_void;
    pub(crate) fn usb_role_switch_set_role(sw: *mut c_void, role: u32) -> i32;
    pub(crate) fn usb_role_switch_put(sw: *mut c_void);
}
