// SPDX-License-Identifier: GPL-2.0-only
use super::ffi::Borrowed;
use core::ffi::{c_char, c_void};
use kernel::bindings as b;

pub(crate) use super::input_ff::ff_device;
opaque!(input_dev_poller, 136);
opaque!(input_handle, 88);
opaque!(input_mt, 32);

#[repr(C)]
pub(crate) struct input_dev {
    pub(crate) name: *const c_char,
    pub(crate) phys: *const c_char,
    pub(crate) uniq: *const c_char,
    pub(crate) id: input_id,
    pub(crate) propbit: [usize; 1],
    pub(crate) evbit: [usize; 1],
    pub(crate) keybit: [usize; 12],
    pub(crate) relbit: [usize; 1],
    pub(crate) absbit: [usize; 1],
    pub(crate) mscbit: [usize; 1],
    pub(crate) ledbit: [usize; 1],
    pub(crate) sndbit: [usize; 1],
    pub(crate) ffbit: [usize; 2],
    pub(crate) swbit: [usize; 1],
    pub(crate) hint_events_per_packet: u32,
    pub(crate) keycodemax: u32,
    pub(crate) keycodesize: u32,
    pub(crate) keycode: *mut c_void,
    pub(crate) setkeycode:
        Option<unsafe extern "C" fn(*mut input_dev, *const input_keymap_entry, *mut u32) -> i32>,
    pub(crate) getkeycode:
        Option<unsafe extern "C" fn(*mut input_dev, *mut input_keymap_entry) -> i32>,
    pub(crate) ff: *mut ff_device,
    pub(crate) poller: *mut input_dev_poller,
    pub(crate) repeat_key: u32,
    pub(crate) timer: b::timer_list,
    pub(crate) rep: [i32; 2],
    pub(crate) mt: *mut input_mt,
    pub(crate) absinfo: *mut input_absinfo,
    pub(crate) key: [usize; 12],
    pub(crate) led: [usize; 1],
    pub(crate) snd: [usize; 1],
    pub(crate) sw: [usize; 1],
    pub(crate) open: Option<unsafe extern "C" fn(*mut input_dev) -> i32>,
    pub(crate) close: Option<unsafe extern "C" fn(*mut input_dev)>,
    pub(crate) flush: Option<unsafe extern "C" fn(*mut input_dev, *mut b::file) -> i32>,
    pub(crate) event: Option<unsafe extern "C" fn(*mut input_dev, u32, u32, i32) -> i32>,
    pub(crate) grab: *mut input_handle,
    pub(crate) event_lock: b::spinlock,
    pub(crate) mutex: b::mutex,
    pub(crate) users: u32,
    pub(crate) going_away: bool,
    pub(crate) dev: b::device,
    pub(crate) h_list: b::list_head,
    pub(crate) node: b::list_head,
    pub(crate) num_vals: u32,
    pub(crate) max_vals: u32,
    pub(crate) vals: *mut input_value,
    pub(crate) devres_managed: bool,
    pub(crate) timestamp: [i64; 3],
    pub(crate) inhibited: bool,
    pub(crate) __kabi_reserved1: u64,
    pub(crate) __kabi_reserved2: u64,
    pub(crate) __kabi_reserved3: u64,
    pub(crate) __kabi_reserved4: u64,
}
layout!(input_dev, 1600, name: 0, phys: 8, uniq: 16, id: 24, propbit: 32,
    evbit: 40, keybit: 48, relbit: 144, absbit: 152, mscbit: 160, ledbit: 168,
    sndbit: 176, ffbit: 184, swbit: 200, hint_events_per_packet: 208, keycodemax: 212,
    keycodesize: 216, keycode: 224, setkeycode: 232, getkeycode: 240, ff: 248,
    poller: 256, repeat_key: 264, timer: 272, rep: 312, mt: 320, absinfo: 328,
    key: 336, led: 432, snd: 440, sw: 448, open: 456, close: 464, flush: 472,
    event: 480, grab: 488, event_lock: 496, mutex: 504, users: 544, going_away: 548,
    dev: 552, h_list: 1480, node: 1496, num_vals: 1512, max_vals: 1516, vals: 1520,
    devres_managed: 1528, timestamp: 1536, inhibited: 1560, __kabi_reserved1: 1568,
    __kabi_reserved2: 1576, __kabi_reserved3: 1584, __kabi_reserved4: 1592,);

#[repr(C)]
pub(crate) struct input_id {
    pub(crate) bustype: u16,
    pub(crate) vendor: u16,
    pub(crate) product: u16,
    pub(crate) version: u16,
}
layout!(input_id, 8, bustype: 0, vendor: 2, product: 4, version: 6,);

#[repr(C)]
pub(crate) struct input_keymap_entry {
    pub(crate) flags: u8,
    pub(crate) len: u8,
    pub(crate) index: u16,
    pub(crate) keycode: u32,
    pub(crate) scancode: [u8; 32],
}
layout!(input_keymap_entry, 40, flags: 0, len: 1, index: 2, keycode: 4, scancode: 8,);

#[repr(C)]
pub(crate) struct input_absinfo {
    pub(crate) value: i32,
    pub(crate) minimum: i32,
    pub(crate) maximum: i32,
    pub(crate) fuzz: i32,
    pub(crate) flat: i32,
    pub(crate) resolution: i32,
}
layout!(input_absinfo, 24, value: 0, minimum: 4, maximum: 8, fuzz: 12, flat: 16,
    resolution: 20,);

#[repr(C)]
pub(crate) struct input_value {
    pub(crate) type_: u16,
    pub(crate) code: u16,
    pub(crate) value: i32,
}
layout!(input_value, 8, type_: 0, code: 2, value: 4,);

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn devm_input_allocate_device(dev: *mut b::device) -> *mut input_dev;
    pub(crate) fn input_register_device(dev: *mut input_dev) -> i32;
    pub(crate) fn input_set_capability(dev: *mut input_dev, type_: u32, code: u32);
    pub(crate) fn input_event(dev: *mut input_dev, type_: u32, code: u32, value: i32);
    pub(crate) fn input_set_abs_params(
        dev: *mut input_dev,
        axis: u32,
        min: i32,
        max: i32,
        fuzz: i32,
        flat: i32,
    );
    pub(crate) fn input_mt_init_slots(dev: *mut input_dev, num_slots: u32, flags: u32) -> i32;
    pub(crate) fn input_mt_report_slot_state(
        dev: *mut input_dev,
        tool_type: u32,
        active: bool,
    ) -> bool;
    pub(crate) fn input_mt_sync_frame(dev: *mut input_dev);
}

pub(crate) const EV_SYN: u32 = 0;
pub(crate) const SYN_REPORT: u32 = 0;
pub(crate) const EV_KEY: u32 = 1;
pub(crate) const EV_ABS: u32 = 3;
pub(crate) const ABS_MT_SLOT: u32 = 0x2f;

pub(crate) unsafe fn input_sync(dev: *mut input_dev) {
    unsafe { input_event(dev, EV_SYN, SYN_REPORT, 0) }
}
pub(crate) unsafe fn input_report_key(dev: *mut input_dev, code: u32, value: i32) {
    unsafe { input_event(dev, EV_KEY, code, i32::from(value != 0)) }
}
pub(crate) unsafe fn input_report_abs(dev: *mut input_dev, code: u32, value: i32) {
    unsafe { input_event(dev, EV_ABS, code, value) }
}
pub(crate) unsafe fn input_mt_slot(dev: *mut input_dev, slot: i32) {
    unsafe { input_report_abs(dev, ABS_MT_SLOT, slot) }
}

impl Borrowed<'_, input_dev> {
    pub(crate) fn event(&self, kind: u32, code: u32, value: i32) {
        unsafe { input_event(self.ptr(), kind, code, value) }
    }
}
