// SPDX-License-Identifier: GPL-2.0-only
use super::ffi::Borrowed;
use core::ffi::{c_char, c_void};
use kernel::bindings as b;

opaque!(i2c_adapter_quirks, 24);
opaque!(i2c_bus_recovery_info, 104);
opaque!(i2c_lock_operations, 24);

// Preserve the enum tag in the CFI type of `alert` even with I2C_SMBUS=n.
#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum i2c_alert_protocol {
    I2C_PROTOCOL_SMBUS_ALERT = 0,
    I2C_PROTOCOL_SMBUS_HOST_NOTIFY = 1,
}
pub(crate) use i2c_alert_protocol::*;
const _: () = assert!(core::mem::size_of::<i2c_alert_protocol>() == 4);

#[repr(C)]
pub(crate) struct i2c_driver {
    pub(crate) class: u32,
    pub(crate) probe: Option<unsafe extern "C" fn(*mut i2c_client) -> i32>,
    pub(crate) remove: Option<unsafe extern "C" fn(*mut i2c_client)>,
    pub(crate) shutdown: Option<unsafe extern "C" fn(*mut i2c_client)>,
    pub(crate) alert: Option<unsafe extern "C" fn(*mut i2c_client, i2c_alert_protocol, u32)>,
    pub(crate) command: Option<unsafe extern "C" fn(*mut i2c_client, u32, *mut c_void) -> i32>,
    pub(crate) driver: b::device_driver,
    pub(crate) id_table: *const i2c_device_id,
    pub(crate) detect: Option<unsafe extern "C" fn(*mut i2c_client, *mut i2c_board_info) -> i32>,
    pub(crate) address_list: *const u16,
    pub(crate) clients: b::list_head,
    pub(crate) flags: u32,
}
layout!(i2c_driver, 272, class: 0, probe: 8, remove: 16, shutdown: 24, alert: 32,
    command: 40, driver: 48, id_table: 224, detect: 232, address_list: 240,
    clients: 248, flags: 264,);

#[repr(C)]
pub(crate) struct i2c_client {
    pub(crate) flags: u16,
    pub(crate) addr: u16,
    pub(crate) name: [c_char; 20],
    pub(crate) adapter: *mut i2c_adapter,
    pub(crate) dev: b::device,
    pub(crate) init_irq: i32,
    pub(crate) irq: i32,
    pub(crate) detected: b::list_head,
    pub(crate) devres_group_id: *mut c_void,
    pub(crate) debugfs: *mut b::dentry,
}
layout!(i2c_client, 1000, flags: 0, addr: 2, name: 4, adapter: 24, dev: 32,
    init_irq: 960, irq: 964, detected: 968, devres_group_id: 984, debugfs: 992,);

#[repr(C)]
pub(crate) struct i2c_adapter {
    pub(crate) owner: *mut b::module,
    pub(crate) class: u32,
    pub(crate) algo: *const i2c_algorithm,
    pub(crate) algo_data: *mut c_void,
    pub(crate) lock_ops: *const i2c_lock_operations,
    pub(crate) bus_lock: b::rt_mutex,
    pub(crate) mux_lock: b::rt_mutex,
    pub(crate) timeout: i32,
    pub(crate) retries: i32,
    pub(crate) dev: b::device,
    pub(crate) locked_flags: usize,
    pub(crate) nr: i32,
    pub(crate) name: [c_char; 48],
    pub(crate) dev_released: b::completion,
    pub(crate) userspace_clients_lock: b::mutex,
    pub(crate) userspace_clients: b::list_head,
    pub(crate) bus_recovery_info: *mut i2c_bus_recovery_info,
    pub(crate) quirks: *const i2c_adapter_quirks,
    pub(crate) host_notify_domain: *mut b::irq_domain,
    pub(crate) bus_regulator: *mut b::regulator,
    pub(crate) debugfs: *mut b::dentry,
    pub(crate) addrs_in_instantiation: [usize; 2],
}
layout!(i2c_adapter, 1248, owner: 0, class: 8, algo: 16, algo_data: 24, lock_ops: 32,
    bus_lock: 40, mux_lock: 72, timeout: 104, retries: 108, dev: 112, locked_flags: 1040,
    nr: 1048, name: 1052, dev_released: 1104, userspace_clients_lock: 1136,
    userspace_clients: 1176, bus_recovery_info: 1192, quirks: 1200, host_notify_domain: 1208,
    bus_regulator: 1216, debugfs: 1224, addrs_in_instantiation: 1232,);

#[repr(C)]
pub(crate) struct i2c_algorithm {
    /// The C header also calls these union members master_xfer and master_xfer_atomic.
    pub(crate) xfer: Option<unsafe extern "C" fn(*mut i2c_adapter, *mut i2c_msg, i32) -> i32>,
    pub(crate) xfer_atomic:
        Option<unsafe extern "C" fn(*mut i2c_adapter, *mut i2c_msg, i32) -> i32>,
    pub(crate) smbus_xfer: Option<
        unsafe extern "C" fn(
            *mut i2c_adapter,
            u16,
            u16,
            c_char,
            u8,
            i32,
            *mut i2c_smbus_data,
        ) -> i32,
    >,
    pub(crate) smbus_xfer_atomic: Option<
        unsafe extern "C" fn(
            *mut i2c_adapter,
            u16,
            u16,
            c_char,
            u8,
            i32,
            *mut i2c_smbus_data,
        ) -> i32,
    >,
    pub(crate) functionality: Option<unsafe extern "C" fn(*mut i2c_adapter) -> u32>,
}
layout!(i2c_algorithm, 40, xfer: 0, xfer_atomic: 8, smbus_xfer: 16, smbus_xfer_atomic: 24,
    functionality: 32,);

#[repr(C)]
pub(crate) struct i2c_msg {
    pub(crate) addr: u16,
    pub(crate) flags: u16,
    pub(crate) len: u16,
    pub(crate) buf: *mut u8,
}
layout!(i2c_msg, 16, addr: 0, flags: 2, len: 4, buf: 8,);

pub(crate) use b::i2c_device_id;
layout!(i2c_device_id, 32, name: 0, driver_data: 24,);

#[repr(C)]
pub(crate) union i2c_smbus_data {
    pub(crate) byte: u8,
    pub(crate) word: u16,
    pub(crate) block: [u8; 34],
}
layout!(i2c_smbus_data, 34, byte: 0, word: 0, block: 0,);

#[repr(C)]
pub(crate) struct i2c_board_info {
    pub(crate) type_: [c_char; 20],
    pub(crate) flags: u16,
    pub(crate) addr: u16,
    pub(crate) dev_name: *const c_char,
    pub(crate) platform_data: *mut c_void,
    pub(crate) fwnode: *mut b::fwnode_handle,
    pub(crate) swnode: *const b::software_node,
    pub(crate) resources: *const b::resource,
    pub(crate) num_resources: u32,
    pub(crate) irq: i32,
}
layout!(i2c_board_info, 72, type_: 0, flags: 20, addr: 22, dev_name: 24,
    platform_data: 32, fwnode: 40, swnode: 48, resources: 56, num_resources: 64,
    irq: 68,);

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn i2c_register_driver(owner: *mut b::module, driver: *mut i2c_driver) -> i32;
    pub(crate) fn i2c_del_driver(driver: *mut i2c_driver);
    pub(crate) fn i2c_add_numbered_adapter(adap: *mut i2c_adapter) -> i32;
    pub(crate) fn i2c_del_adapter(adap: *mut i2c_adapter);
    pub(crate) fn i2c_transfer(adap: *mut i2c_adapter, msgs: *mut i2c_msg, num: i32) -> i32;
    pub(crate) fn i2c_smbus_read_byte_data(client: *const i2c_client, command: u8) -> i32;
    pub(crate) fn i2c_smbus_read_word_data(client: *const i2c_client, command: u8) -> i32;
    pub(crate) fn i2c_smbus_read_i2c_block_data(
        client: *const i2c_client,
        command: u8,
        length: u8,
        values: *mut u8,
    ) -> i32;
    pub(crate) fn i2c_smbus_write_byte_data(
        client: *const i2c_client,
        command: u8,
        value: u8,
    ) -> i32;
    pub(crate) fn i2c_smbus_write_word_data(
        client: *const i2c_client,
        command: u8,
        value: u16,
    ) -> i32;
    pub(crate) fn i2c_smbus_write_i2c_block_data(
        client: *const i2c_client,
        command: u8,
        length: u8,
        values: *const u8,
    ) -> i32;
}

pub(crate) unsafe fn i2c_set_clientdata(client: *mut i2c_client, data: *mut c_void) {
    unsafe { b::dev_set_drvdata(&raw mut (*client).dev, data) }
}

pub(crate) unsafe fn i2c_get_clientdata(client: *const i2c_client) -> *mut c_void {
    unsafe { b::dev_get_drvdata(&raw const (*client).dev) }
}

impl Borrowed<'_, i2c_client> {
    pub(crate) fn read_byte(&self, reg: u8) -> Result<u8, i32> {
        match unsafe { i2c_smbus_read_byte_data(self.ptr(), reg) } {
            err if err < 0 => Err(err),
            byte => Ok(byte as u8),
        }
    }

    pub(crate) fn write_byte(&self, reg: u8, val: u8) -> i32 {
        unsafe { i2c_smbus_write_byte_data(self.ptr(), reg, val) }
    }
}
