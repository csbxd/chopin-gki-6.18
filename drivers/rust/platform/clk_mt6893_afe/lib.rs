// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 audsys clock provider and child platform devices.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/clk_afe.rs"]
pub mod gates;
#[rustfmt::skip]
#[path = "../../kmi/mod.rs"]
mod kmi;

use core::{mem, ptr};
use gates::{GateSpec, AUD_GATES, CLK_AUD_NR_CLK};
use kernel::{bindings as b, error, prelude::*};
use kmi::{
    clk::{self, clk_hw, clk_init_data, clk_ops},
    platform as p, regmap,
};

module! {
    type: Mt6893Afe,
    name: "clk_mt6893_afe",
    authors: ["Chopin"],
    description: "MediaTek MT6893 audio clocks driver",
    license: "GPL",
    alias: [
        "of:N*T*Cmediatek,mt6893-audsys",
        "of:N*T*Cmediatek,mt6893-audsysC*",
    ],
}

// TODO(C1-wire): fold these shared C1 imports into the group above after integration.
mod kmi_ext {
    pub(super) use super::kmi::{of::devm_of_platform_populate, regmap::device_node_to_regmap};
    pub(super) type OneCell = super::clk::OneCell<{ super::CLK_AUD_NR_CLK }>;
}

struct Mt6893Afe;

static DRIVER: p::PlatformDriver = p::PlatformDriver::new();
static MATCHES: p::Matches<2> = p::Matches::new([c"mediatek,mt6893-audsys", c""]);

#[repr(C)]
struct Gate {
    hw: clk_hw,
    map: *mut b::regmap,
    spec: *const GateSpec,
}

// As in mtk_clk_gate_ops_no_setclr, the shared MMIO regmap is accessed under
// the CCF enable lock. No sleeping prepare/unprepare callbacks are needed.
static OPS: clk_ops = clk_ops {
    enable: Some(enable),
    disable: Some(disable),
    is_enabled: Some(is_enabled),
    // SAFETY: the remaining fields are optional function pointers.
    ..unsafe { mem::zeroed() }
};

unsafe fn update(hw: *mut clk_hw, on: bool) -> i32 {
    // SAFETY: CCF calls us with the embedded hw while the devm gate is
    // registered. Its syscon map and static descriptor outlive registration.
    unsafe {
        let gate = kernel::container_of!(hw, Gate, hw);
        let spec = &*(*gate).spec;
        let (mask, value) = if on {
            gates::enable_update(spec.bit)
        } else {
            gates::disable_update(spec.bit)
        };
        regmap::regmap_update_bits_base(
            (*gate).map,
            spec.reg_offset,
            mask,
            value,
            ptr::null_mut(),
            false,
            false,
        )
    }
}

unsafe extern "C" fn enable(hw: *mut clk_hw) -> i32 {
    // SAFETY: the registration invariant above holds for all OPS callbacks.
    unsafe { update(hw, true) }
}

unsafe extern "C" fn disable(hw: *mut clk_hw) {
    // SAFETY: same as enable.
    unsafe { update(hw, false) };
}

unsafe extern "C" fn is_enabled(hw: *mut clk_hw) -> i32 {
    // SAFETY: same as enable. Only interpret a successful read.
    unsafe {
        let gate = kernel::container_of!(hw, Gate, hw);
        let spec = &*(*gate).spec;
        let mut value = 0;
        let rc = regmap::regmap_read((*gate).map, spec.reg_offset, &mut value);
        if rc != 0 {
            // CCF converts this result to bool, so an errno would mean enabled.
            return 0;
        }
        gates::is_enabled(value, spec.bit) as i32
    }
}

unsafe extern "C" fn probe(pdev: *mut b::platform_device) -> i32 {
    // SAFETY: platform core owns pdev throughout probe. Both allocations
    // precede all devm registrations, so callbacks cannot outlive storage.
    unsafe {
        let dev = &raw mut (*pdev).dev;
        let node = (*dev).of_node;
        if node.is_null() {
            return -(b::ENODEV as i32);
        }
        let map = match error::from_err_ptr(kmi_ext::device_node_to_regmap(node)) {
            Ok(map) => map,
            Err(e) => return e.to_errno(),
        };
        let provider = p::devm_kzalloc(dev, mem::size_of::<kmi_ext::OneCell>(), b::GFP_KERNEL)
            .cast::<kmi_ext::OneCell>();
        let gates = p::devm_kzalloc(dev, mem::size_of::<[Gate; CLK_AUD_NR_CLK]>(), b::GFP_KERNEL)
            .cast::<Gate>();
        if provider.is_null() || gates.is_null() {
            return -(b::ENOMEM as i32);
        }
        provider.write(kmi_ext::OneCell::new());
        for (i, spec) in AUD_GATES.iter().enumerate() {
            // The allocation has exactly AUD_GATES.len() gate objects.
            let gate = gates.add(i);
            (*gate).map = map;
            (*gate).spec = spec;
            // CCF consumes init and parent_names synchronously, as in
            // mtk_clk_register_gate. Names and ops have static lifetime.
            let parent = spec.parent.as_ptr();
            let init = clk_init_data {
                name: spec.name.as_ptr(),
                ops: &OPS,
                parent_names: &parent,
                parent_data: ptr::null(),
                parent_hws: ptr::null_mut(),
                num_parents: 1,
                flags: spec.flags as usize,
            };
            (*gate).hw.init = &init;
            let hw = &raw mut (*gate).hw;
            let rc = clk::devm_clk_hw_register(dev, hw);
            if rc < 0 {
                return rc;
            }
            if let Err(rc) = (*provider).set(spec.id as usize, hw) {
                return rc;
            }
        }
        let rc = clk::devm_of_clk_add_hw_provider(
            dev,
            Some(clk::of_clk_hw_onecell_get),
            (*provider).as_data_ptr(),
        );
        if rc < 0 {
            return rc;
        }
        // Last in, first out: devres depopulates children before removing
        // the provider and gates. No separate remove callback is required.
        kmi_ext::devm_of_platform_populate(dev)
    }
}

impl kernel::Module for Mt6893Afe {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        // SAFETY: single module registration, static driver and OF table.
        unsafe {
            error::to_result(DRIVER.register(
                owner.as_ptr(),
                c"clk-mt6893-aud",
                MATCHES.as_ptr(),
                probe,
                None,
            ))?;
        }
        Ok(Self)
    }
}

impl Drop for Mt6893Afe {
    fn drop(&mut self) {
        // SAFETY: construction requires successful registration.
        unsafe { DRIVER.unregister() };
    }
}
