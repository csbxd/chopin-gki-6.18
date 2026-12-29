// SPDX-License-Identifier: GPL-2.0-only
//! Common Clock Framework interface to the serialized FHCTL provider.
use crate::{kmi::clk, mfg, with_controller, CCF_KHZ};
use core::{ffi::c_void, mem, ptr, sync::atomic::Ordering};
use kernel::{
    bindings as b,
    error::{to_result, Result},
};

unsafe extern "C" fn recalc(_: *mut clk::clk_hw, _: usize) -> usize {
    CCF_KHZ.load(Ordering::Acquire) as usize * 1000
}

unsafe extern "C" fn round(_: *mut clk::clk_hw, hz: usize, _: *mut usize) -> isize {
    mfg::round_rate(hz) as isize
}

#[no_mangle]
unsafe extern "C" fn chopin_mfg_set_rate(_: *mut clk::clk_hw, hz: usize, _: usize) -> i32 {
    with_controller(|m, policy| {
        policy.before_rate(m);
        m.set_rate(hz)
    })
}

unsafe extern "C" fn get(_: *mut b::of_phandle_args, data: *mut c_void) -> *mut clk::clk_hw {
    data.cast()
}

static OPS: clk::clk_ops = clk::clk_ops {
    recalc_rate: Some(recalc),
    round_rate: Some(round),
    set_rate: Some(chopin_mfg_set_rate),
    ..unsafe { mem::zeroed() }
};

/// CCF consumes init synchronously. The hw object stays pinned until devres
/// removes the OF provider, then unregisters the clock.
pub(crate) unsafe fn register(dev: *mut b::device, hw: *mut clk::clk_hw) -> Result {
    let init = clk::clk_init_data {
        name: c"chopin-mfg-dvfs".as_ptr(),
        ops: &OPS,
        flags: 1 << 6, // CLK_GET_RATE_NOCACHE
        parent_names: ptr::null(),
        parent_data: ptr::null(),
        parent_hws: ptr::null_mut(),
        num_parents: 0,
    };
    unsafe {
        (*hw).init = &init;
        to_result(clk::devm_clk_hw_register(dev, hw))?;
        to_result(clk::devm_of_clk_add_hw_provider(dev, Some(get), hw.cast()))
    }
}
