// SPDX-License-Identifier: GPL-2.0-only
use kernel::bindings as b;

// The generated b::cdev is a pointer-only placeholder; rtc_device embeds it.
opaque!(cdev, 136);

/// Pass THIS_MODULE explicitly, as in the C devm_rtc_register_device macro.
pub(crate) unsafe fn devm_rtc_register_device(owner: *mut b::module, rtc: *mut rtc_device) -> i32 {
    unsafe { __devm_rtc_register_device(owner, rtc) }
}

#[repr(C)]
pub(crate) struct rtc_class_ops {
    pub(crate) ioctl: Option<unsafe extern "C" fn(*mut b::device, u32, usize) -> i32>,
    pub(crate) read_time: Option<unsafe extern "C" fn(*mut b::device, *mut rtc_time) -> i32>,
    pub(crate) set_time: Option<unsafe extern "C" fn(*mut b::device, *mut rtc_time) -> i32>,
    pub(crate) read_alarm: Option<unsafe extern "C" fn(*mut b::device, *mut rtc_wkalrm) -> i32>,
    pub(crate) set_alarm: Option<unsafe extern "C" fn(*mut b::device, *mut rtc_wkalrm) -> i32>,
    pub(crate) proc: Option<unsafe extern "C" fn(*mut b::device, *mut b::seq_file) -> i32>,
    pub(crate) alarm_irq_enable: Option<unsafe extern "C" fn(*mut b::device, u32) -> i32>,
    pub(crate) read_offset: Option<unsafe extern "C" fn(*mut b::device, *mut isize) -> i32>,
    pub(crate) set_offset: Option<unsafe extern "C" fn(*mut b::device, isize) -> i32>,
    pub(crate) param_get: Option<unsafe extern "C" fn(*mut b::device, *mut rtc_param) -> i32>,
    pub(crate) param_set: Option<unsafe extern "C" fn(*mut b::device, *mut rtc_param) -> i32>,
    pub(crate) __kabi_reserved1: u64,
}
layout!(rtc_class_ops, 96, ioctl: 0, read_time: 8, set_time: 16, read_alarm: 24,
    set_alarm: 32, proc: 40, alarm_irq_enable: 48, read_offset: 56, set_offset: 64,
    param_get: 72, param_set: 80, __kabi_reserved1: 88,);

#[repr(C)]
pub(crate) struct rtc_time {
    pub(crate) tm_sec: i32,
    pub(crate) tm_min: i32,
    pub(crate) tm_hour: i32,
    pub(crate) tm_mday: i32,
    pub(crate) tm_mon: i32,
    pub(crate) tm_year: i32,
    pub(crate) tm_wday: i32,
    pub(crate) tm_yday: i32,
    pub(crate) tm_isdst: i32,
}
layout!(rtc_time, 36, tm_sec: 0, tm_min: 4, tm_hour: 8, tm_mday: 12, tm_mon: 16,
    tm_year: 20, tm_wday: 24, tm_yday: 28, tm_isdst: 32,);

#[repr(C)]
pub(crate) struct rtc_wkalrm {
    pub(crate) enabled: u8,
    pub(crate) pending: u8,
    pub(crate) time: rtc_time,
}
layout!(rtc_wkalrm, 40, enabled: 0, pending: 1, time: 4,);

#[repr(C)]
pub(crate) struct rtc_device {
    pub(crate) dev: b::device,
    pub(crate) owner: *mut b::module,
    pub(crate) id: i32,
    pub(crate) ops: *const rtc_class_ops,
    pub(crate) ops_lock: b::mutex,
    pub(crate) char_dev: cdev,
    pub(crate) flags: usize,
    pub(crate) irq_data: usize,
    pub(crate) irq_lock: b::spinlock,
    pub(crate) irq_queue: b::wait_queue_head,
    pub(crate) async_queue: *mut b::fasync_struct,
    pub(crate) irq_freq: i32,
    pub(crate) max_user_freq: i32,
    pub(crate) timerqueue: b::timerqueue_head,
    pub(crate) aie_timer: rtc_timer,
    pub(crate) uie_rtctimer: rtc_timer,
    pub(crate) pie_timer: b::hrtimer,
    pub(crate) pie_enabled: i32,
    pub(crate) irqwork: b::work_struct,
    pub(crate) set_offset_nsec: usize,
    pub(crate) features: [usize; 1],
    pub(crate) range_min: i64,
    pub(crate) range_max: u64,
    pub(crate) alarm_offset_max: u64,
    pub(crate) start_secs: i64,
    pub(crate) offset_secs: i64,
    pub(crate) set_start_time: bool,
    pub(crate) __kabi_reserved1: u64,
}
layout!(rtc_device, 1512, dev: 0, owner: 928, id: 936, ops: 944, ops_lock: 952,
    char_dev: 992, flags: 1128, irq_data: 1136, irq_lock: 1144, irq_queue: 1152,
    async_queue: 1176, irq_freq: 1184, max_user_freq: 1188, timerqueue: 1192,
    aie_timer: 1208, uie_rtctimer: 1272, pie_timer: 1336, pie_enabled: 1400,
    irqwork: 1408, set_offset_nsec: 1440, features: 1448, range_min: 1456,
    range_max: 1464, alarm_offset_max: 1472, start_secs: 1480, offset_secs: 1488,
    set_start_time: 1496, __kabi_reserved1: 1504,);

#[repr(C)]
pub(crate) struct rtc_timer {
    pub(crate) node: b::timerqueue_node,
    pub(crate) period: i64,
    pub(crate) func: Option<unsafe extern "C" fn(*mut rtc_device)>,
    pub(crate) rtc: *mut rtc_device,
    pub(crate) enabled: i32,
}
layout!(rtc_timer, 64, node: 0, period: 32, func: 40, rtc: 48, enabled: 56,);

#[repr(C)]
pub(crate) struct rtc_param {
    pub(crate) param: u64,
    pub(crate) uvalue: u64,
    pub(crate) index: u32,
    pub(crate) __pad: u32,
}
layout!(rtc_param, 24, param: 0, uvalue: 8, index: 16, __pad: 20,);

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn devm_rtc_allocate_device(dev: *mut b::device) -> *mut rtc_device;
    pub(crate) fn __devm_rtc_register_device(owner: *mut b::module, rtc: *mut rtc_device) -> i32;
    pub(crate) fn rtc_update_irq(rtc: *mut rtc_device, num: usize, events: usize);
}
