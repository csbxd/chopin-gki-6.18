// SPDX-License-Identifier: GPL-2.0-only
pub(crate) use b::{devm_request_threaded_irq, disable_irq, disable_irq_nosync, enable_irq};
use kernel::bindings as b;

// irqreturn_t carries the C enum kCFI encoding in bindgen; do not use u32.
pub(crate) unsafe fn devm_request_irq(
    dev: *mut b::device,
    irq: u32,
    handler: b::irq_handler_t,
    flags: usize,
    name: *const core::ffi::c_char,
    data: *mut core::ffi::c_void,
) -> i32 {
    unsafe { devm_request_threaded_irq(dev, irq, handler, None, flags, name, data) }
}

pub(crate) unsafe fn enable_irq_wake(irq: u32) -> i32 {
    unsafe { b::irq_set_irq_wake(irq, 1) }
}
pub(crate) unsafe fn disable_irq_wake(irq: u32) -> i32 {
    unsafe { b::irq_set_irq_wake(irq, 0) }
}

pub(crate) fn synchronize(irq: u32) {
    unsafe { b::synchronize_irq(irq) }
}

/// Equivalent to cpumask_equal(mask, cpu_possible_mask) on this GKI.
pub(crate) fn all_possible(mask: &b::cpumask) -> bool {
    const { assert!(b::NR_CPUS < 64) };
    // Both globals are read-only after SMP setup.
    let (count, possible) = unsafe { (b::nr_cpu_ids, b::__cpu_possible_mask.bits[0]) };
    (mask.bits[0] ^ possible) & (1usize.wrapping_shl(count) - 1) == 0
}
