// SPDX-License-Identifier: GPL-2.0-only
//! Fake frequency QoS backend for the production idle worker in test_p0.py.
#![deny(unsafe_op_in_unsafe_fn)]
struct Policy {
    min: u32,
    constraints: bool,
    notifications: Vec<bool>,
}
mod b {
    use super::*;
    pub use std::cmp::Ordering::Greater as freq_qos_req_type_FREQ_QOS_MAX;
    pub unsafe fn freq_qos_add_request(
        fail: *mut bool,
        ptr: *mut bool,
        _: std::cmp::Ordering,
        min: i32,
    ) -> i32 {
        assert_eq!(min, 400000);
        if unsafe { *fail } {
            return -5;
        }
        unsafe {
            *ptr = true;
        }
        1
    }
    pub unsafe fn freq_qos_remove_request(ptr: *mut bool) {
        assert!(unsafe { std::mem::take(&mut *ptr) });
    }
    pub unsafe fn refresh_frequency_limits(p: *mut Policy) {
        // Defer policy acquisition until after the caller releases rwsem.
        unsafe {
            (*p).notifications.push(true);
        }
    }
}
#[test]
fn deferred_policy_notifier() {
    for fail in [false, true] {
        let mut policy = Policy {
            min: 400000,
            constraints: fail,
            notifications: vec![],
        };
        let mut limit = false;
        let p = &raw mut policy;
        unsafe {
            include!(concat!(env!("TRACE_DIR"), "/qos.rs"));
        }
        assert!(!limit);
        assert_eq!(policy.notifications.len(), if fail { 0 } else { 2 });
    }
}
