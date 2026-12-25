// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 GICv3 one-of-N routing for media interrupts.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../hw/src/irq.rs"]
pub mod irq;
#[path = "../../kmi/mod.rs"]
mod kmi;

use core::ffi::c_void;
use kernel::{bindings as b, prelude::*};
use kmi::vendor_hook::*;

module! {
    type: ChopinIrq,
    name: "chopin_irq",
    authors: ["Chopin"],
    description: "MT6893 media SPI routing",
    license: "GPL",
}

struct ChopinIrq;

// trace/hooks/gic_v3.h supplies live irq_data, mask, IROUTER value and MMIO.
unsafe extern "C" fn set_affinity(
    _: *mut c_void,
    d: *mut b::irq_data,
    mask: *const b::cpumask,
    affinity: *mut u64,
    force: bool,
    base: *mut c_void,
    _: *mut c_void,
    _: u64,
) {
    unsafe {
        if let Some(value) = irq::route(
            (*d).hwirq,
            force,
            || kmi::irq::all_possible(&*mask),
            |off| kmi::io::Register::new(base.add(off)).read(),
        ) {
            *affinity = value;
        }
    }
}

impl kernel::Module for ChopinIrq {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            restricted(
                owner,
                &raw mut __tracepoint_android_rvh_gic_v3_set_affinity,
                set_affinity as *mut c_void,
            )?;
        }
        Ok(Self)
    }
}
