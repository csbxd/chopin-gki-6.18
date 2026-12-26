// SPDX-License-Identifier: GPL-2.0-only
use super::ffi::Borrowed;
use core::ffi::{c_char, c_void};
use kernel::bindings as b;

opaque!(clk_core, 280);

#[repr(C)]
pub(crate) struct clk_hw {
    pub(crate) core: *mut clk_core,
    pub(crate) clk: *mut b::clk,
    pub(crate) init: *const clk_init_data,
}
layout!(clk_hw, 24, core: 0, clk: 8, init: 16,);

#[repr(C)]
pub(crate) struct clk_init_data {
    pub(crate) name: *const c_char,
    pub(crate) ops: *const clk_ops,
    pub(crate) parent_names: *const *const c_char,
    pub(crate) parent_data: *const clk_parent_data,
    pub(crate) parent_hws: *mut *const clk_hw,
    pub(crate) num_parents: u8,
    pub(crate) flags: usize,
}
layout!(clk_init_data, 56, name: 0, ops: 8, parent_names: 16, parent_data: 24,
    parent_hws: 32, num_parents: 40, flags: 48,);

#[repr(C)]
pub(crate) struct clk_ops {
    pub(crate) prepare: Option<unsafe extern "C" fn(*mut clk_hw) -> i32>,
    pub(crate) unprepare: Option<unsafe extern "C" fn(*mut clk_hw)>,
    pub(crate) is_prepared: Option<unsafe extern "C" fn(*mut clk_hw) -> i32>,
    pub(crate) unprepare_unused: Option<unsafe extern "C" fn(*mut clk_hw)>,
    pub(crate) enable: Option<unsafe extern "C" fn(*mut clk_hw) -> i32>,
    pub(crate) disable: Option<unsafe extern "C" fn(*mut clk_hw)>,
    pub(crate) is_enabled: Option<unsafe extern "C" fn(*mut clk_hw) -> i32>,
    pub(crate) disable_unused: Option<unsafe extern "C" fn(*mut clk_hw)>,
    pub(crate) save_context: Option<unsafe extern "C" fn(*mut clk_hw) -> i32>,
    pub(crate) restore_context: Option<unsafe extern "C" fn(*mut clk_hw)>,
    pub(crate) recalc_rate: Option<unsafe extern "C" fn(*mut clk_hw, usize) -> usize>,
    pub(crate) round_rate: Option<unsafe extern "C" fn(*mut clk_hw, usize, *mut usize) -> isize>,
    pub(crate) determine_rate:
        Option<unsafe extern "C" fn(*mut clk_hw, *mut clk_rate_request) -> i32>,
    pub(crate) set_parent: Option<unsafe extern "C" fn(*mut clk_hw, u8) -> i32>,
    pub(crate) get_parent: Option<unsafe extern "C" fn(*mut clk_hw) -> u8>,
    pub(crate) set_rate: Option<unsafe extern "C" fn(*mut clk_hw, usize, usize) -> i32>,
    pub(crate) set_rate_and_parent:
        Option<unsafe extern "C" fn(*mut clk_hw, usize, usize, u8) -> i32>,
    pub(crate) recalc_accuracy: Option<unsafe extern "C" fn(*mut clk_hw, usize) -> usize>,
    pub(crate) get_phase: Option<unsafe extern "C" fn(*mut clk_hw) -> i32>,
    pub(crate) set_phase: Option<unsafe extern "C" fn(*mut clk_hw, i32) -> i32>,
    pub(crate) get_duty_cycle: Option<unsafe extern "C" fn(*mut clk_hw, *mut clk_duty) -> i32>,
    pub(crate) set_duty_cycle: Option<unsafe extern "C" fn(*mut clk_hw, *mut clk_duty) -> i32>,
    pub(crate) init: Option<unsafe extern "C" fn(*mut clk_hw) -> i32>,
    pub(crate) terminate: Option<unsafe extern "C" fn(*mut clk_hw)>,
    pub(crate) debug_init: Option<unsafe extern "C" fn(*mut clk_hw, *mut b::dentry)>,
    pub(crate) pre_rate_change: Option<unsafe extern "C" fn(*mut clk_hw, usize, usize) -> i32>,
    pub(crate) post_rate_change: Option<unsafe extern "C" fn(*mut clk_hw, usize, usize) -> i32>,
}
layout!(clk_ops, 216, prepare: 0, unprepare: 8, is_prepared: 16, unprepare_unused: 24,
    enable: 32, disable: 40, is_enabled: 48, disable_unused: 56, save_context: 64,
    restore_context: 72, recalc_rate: 80, round_rate: 88, determine_rate: 96,
    set_parent: 104, get_parent: 112, set_rate: 120, set_rate_and_parent: 128,
    recalc_accuracy: 136, get_phase: 144, set_phase: 152, get_duty_cycle: 160,
    set_duty_cycle: 168, init: 176, terminate: 184, debug_init: 192, pre_rate_change: 200,
    post_rate_change: 208,);

#[repr(C)]
pub(crate) struct clk_hw_onecell_data {
    pub(crate) num: u32,
    /// Flexible array: allocate `num` additional pointers after this header.
    pub(crate) hws: [*mut clk_hw; 0],
}
layout!(clk_hw_onecell_data, 8, num: 0, hws: 8,);

/// Fixed backing storage for clk_hw_onecell_data and its flexible array.
/// On little-endian arm64, num occupies the low u32 and the high u32
/// zeroes the header padding. Keep the C header above as a separate guard.
#[repr(C)]
pub(crate) struct OneCell<const N: usize> {
    num: usize,
    hws: [*mut clk_hw; N],
}

const _: () = {
    assert!(cfg!(target_endian = "little"));
    assert!(core::mem::offset_of!(OneCell<0>, num) == 0);
    assert!(core::mem::offset_of!(OneCell<0>, hws) == 8);
    assert!(core::mem::size_of::<OneCell<24>>() == 200);
    assert!(core::mem::size_of::<OneCell<32>>() == 264);
};

impl<const N: usize> OneCell<N> {
    pub(crate) const fn new() -> Self {
        const { assert!(N <= u32::MAX as usize) };
        Self {
            num: N,
            hws: [core::ptr::null_mut(); N],
        }
    }

    /// Populate before publishing. Each registered hw must outlive the provider.
    pub(crate) fn set(&mut self, index: usize, hw: *mut clk_hw) -> Result<(), i32> {
        let slot = self.hws.get_mut(index).ok_or(-(b::EINVAL as i32))?;
        *slot = hw;
        Ok(())
    }

    /// The caller must pin this allocation through provider removal.
    pub(crate) fn as_data_ptr(&mut self) -> *mut c_void {
        core::ptr::from_mut(self).cast()
    }
}

#[repr(C)]
pub(crate) struct clk_parent_data {
    pub(crate) hw: *const clk_hw,
    pub(crate) fw_name: *const c_char,
    pub(crate) name: *const c_char,
    pub(crate) index: i32,
}
layout!(clk_parent_data, 32, hw: 0, fw_name: 8, name: 16, index: 24,);

#[repr(C)]
pub(crate) struct clk_rate_request {
    pub(crate) core: *mut clk_core,
    pub(crate) rate: usize,
    pub(crate) min_rate: usize,
    pub(crate) max_rate: usize,
    pub(crate) best_parent_rate: usize,
    pub(crate) best_parent_hw: *mut clk_hw,
}
layout!(clk_rate_request, 48, core: 0, rate: 8, min_rate: 16, max_rate: 24,
    best_parent_rate: 32, best_parent_hw: 40,);

#[repr(C)]
pub(crate) struct clk_duty {
    pub(crate) num: u32,
    pub(crate) den: u32,
}
layout!(clk_duty, 8, num: 0, den: 4,);

pub(crate) type ProviderGet =
    unsafe extern "C" fn(*mut b::of_phandle_args, *mut c_void) -> *mut clk_hw;

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn devm_clk_hw_register(dev: *mut b::device, hw: *mut clk_hw) -> i32;
    fn clk_unregister_gate(clk: *mut b::clk);
    pub(crate) fn __clk_hw_register_gate(
        dev: *mut b::device,
        np: *mut b::device_node,
        name: *const c_char,
        parent_name: *const c_char,
        parent_hw: *const clk_hw,
        parent_data: *const clk_parent_data,
        flags: usize,
        reg: *mut c_void,
        bit_idx: u8,
        clk_gate_flags: u8,
        lock: *mut b::spinlock,
    ) -> *mut clk_hw;
    pub(crate) fn devm_of_clk_add_hw_provider(
        dev: *mut b::device,
        get: Option<ProviderGet>,
        data: *mut c_void,
    ) -> i32;
    pub(crate) fn of_clk_hw_onecell_get(
        clkspec: *mut b::of_phandle_args,
        data: *mut c_void,
    ) -> *mut clk_hw;
}

pub(crate) use b::{
    clk_disable_unprepare, clk_get_rate, clk_prepare_enable, clk_set_rate, devm_clk_get,
    devm_clk_get_optional,
};

/// Same arguments and unmanaged lifetime as clk_hw_register_gate().
pub(crate) unsafe fn clk_hw_register_gate(
    dev: *mut b::device,
    name: *const c_char,
    parent: *const c_char,
    flags: usize,
    reg: *mut c_void,
    bit: u8,
    gate_flags: u8,
    lock: *mut b::spinlock_t,
) -> *mut clk_hw {
    unsafe {
        __clk_hw_register_gate(
            dev,
            core::ptr::null_mut(),
            name,
            parent,
            core::ptr::null(),
            core::ptr::null(),
            flags,
            reg,
            bit,
            gate_flags,
            lock,
        )
    }
}

/// Pair with a successful unmanaged gate registration. The GKI exposes
/// clk_unregister_gate; its clk_hw counterpart is trimmed from the KMI.
pub(crate) unsafe fn clk_hw_unregister_gate(hw: *mut clk_hw) {
    unsafe { clk_unregister_gate((*hw).clk) }
}

impl Borrowed<'_, b::clk> {
    pub(crate) fn rate(&self) -> usize {
        unsafe { b::clk_get_rate(self.ptr()) }
    }

    pub(crate) fn set_rate(&self, hz: usize) -> i32 {
        unsafe { b::clk_set_rate(self.ptr(), hz) }
    }
}
