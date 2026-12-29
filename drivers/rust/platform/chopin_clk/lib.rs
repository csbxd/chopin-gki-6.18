// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 infracfg_ao and imp_iic_wrap_{c,n,s,e} clock gate providers.
//! Matches stock 4.14 MT6885/MT6893 mtk_clk_gate_ops_setclr (CLR enables, SET disables).
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/clk.rs"]
pub mod gates;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
use gates::*;
#[path = "../../kmi/mod.rs"]
mod kmi;

use core::{
    ffi::{c_char, c_void},
    mem, ptr,
};
use kernel::{bindings as b, error, prelude::*};
use kmi::{
    clk::{self, clk_hw, clk_init_data, clk_ops, OneCell},
    platform as p, regmap,
};

module! {
    type: ChopinClk,
    name: "chopin_clk",
    authors: ["Chopin"],
    description: "Chopin MT6893 infracfg and I2C wrapper clock gates",
    license: "GPL",
    alias: [
        "of:N*T*Cxiaomi,chopin-infracfg-io", "of:N*T*Cxiaomi,chopin-infracfg-ioC*",
        "of:N*T*Cxiaomi,chopin-iic-wrap-c", "of:N*T*Cxiaomi,chopin-iic-wrap-cC*",
        "of:N*T*Cxiaomi,chopin-iic-wrap-n", "of:N*T*Cxiaomi,chopin-iic-wrap-nC*",
        "of:N*T*Cxiaomi,chopin-iic-wrap-s", "of:N*T*Cxiaomi,chopin-iic-wrap-sC*",
        "of:N*T*Cxiaomi,chopin-iic-wrap-e", "of:N*T*Cxiaomi,chopin-iic-wrap-eC*",
    ],
}

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn syscon_regmap_lookup_by_phandle(
        np: *mut b::device_node,
        property: *const c_char,
    ) -> *mut b::regmap;
}

struct ChopinClk;

#[repr(C)]
struct Gate {
    hw: clk_hw,
    init: clk_init_data,
    parent_ptr: *const c_char,
    base: *mut c_void,
    spec: *const GateSpec,
}

#[repr(C)]
struct FixedClk {
    hw: clk_hw,
    init: clk_init_data,
    parent_ptr: *const c_char,
    rate: usize,
}

static MATCHES: p::Matches<6> = p::Matches::new([
    c"xiaomi,chopin-infracfg-io",
    c"xiaomi,chopin-iic-wrap-c",
    c"xiaomi,chopin-iic-wrap-n",
    c"xiaomi,chopin-iic-wrap-s",
    c"xiaomi,chopin-iic-wrap-e",
    c"",
]);
static DRIVER: p::PlatformDriver = p::PlatformDriver::new();

static GATE_OPS: clk_ops = clk_ops {
    enable: Some(gate_enable),
    disable: Some(gate_disable),
    is_enabled: Some(gate_is_enabled),
    ..unsafe { mem::zeroed() }
};

static FIXED_OPS: clk_ops = clk_ops {
    recalc_rate: Some(fixed_recalc_rate),
    ..unsafe { mem::zeroed() }
};

// CCF holds each devm registration live through its callbacks. Specs are static.
unsafe fn switch(hw: *mut clk_hw, on: bool) {
    unsafe {
        let g = kernel::container_of!(hw, Gate, hw);
        let (off, mask) = (*(*g).spec).command(on);
        b::writel(mask, (*g).base.add(off));
    }
}
unsafe extern "C" fn gate_enable(hw: *mut clk_hw) -> i32 {
    unsafe { switch(hw, true) };
    0
}
unsafe extern "C" fn gate_disable(hw: *mut clk_hw) {
    unsafe { switch(hw, false) };
}
unsafe extern "C" fn gate_is_enabled(hw: *mut clk_hw) -> i32 {
    unsafe {
        let g = kernel::container_of!(hw, Gate, hw);
        let spec = &*(*g).spec;
        spec.enabled(b::readl((*g).base.add(spec.status()))) as i32
    }
}
unsafe extern "C" fn fixed_recalc_rate(hw: *mut clk_hw, _: usize) -> usize {
    unsafe { (*kernel::container_of!(hw, FixedClk, hw)).rate }
}

unsafe fn register_iic_source(dev: *mut b::device) -> i32 {
    unsafe {
        let top = syscon_regmap_lookup_by_phandle((*dev).of_node, c"xiaomi,iic-top".as_ptr());
        if let Err(err) = error::from_err_ptr(top) {
            return err.to_errno();
        }
        let mut raw = 0u32;
        let rc = regmap::regmap_read(top, IIC_MUX, &mut raw);
        if rc < 0 {
            return rc;
        }
        let Some(rate) = iic_rate(raw) else {
            return -(b::EINVAL as i32);
        };
        let fixed =
            p::devm_kzalloc(dev, mem::size_of::<FixedClk>(), b::GFP_KERNEL).cast::<FixedClk>();
        if fixed.is_null() {
            return -(b::ENOMEM as i32);
        }
        (*fixed).rate = rate;
        (*fixed).parent_ptr = c"chopin_i2c0".as_ptr();
        (*fixed).init = clk_init_data {
            name: c"chopin_iic_src".as_ptr(),
            ops: &FIXED_OPS,
            parent_names: &raw const (*fixed).parent_ptr,
            parent_data: ptr::null(),
            parent_hws: ptr::null_mut(),
            num_parents: 1,
            // FixedClk has no hardware gate or .is_enabled callback. CCF
            // uses enable_count, which holds chopin_i2c0 and i2c_sel on.
            flags: 0,
        };
        (*fixed).hw = clk_hw {
            core: ptr::null_mut(),
            clk: ptr::null_mut(),
            init: &raw const (*fixed).init,
        };
        clk::devm_clk_hw_register(dev, &raw mut (*fixed).hw)
    }
}

unsafe extern "C" fn probe(pdev: *mut b::platform_device) -> i32 {
    unsafe {
        let dev = &raw mut (*pdev).dev;
        let node = (*dev).of_node;
        let base = match error::from_err_ptr(p::devm_platform_ioremap_resource(pdev, 0)) {
            Ok(x) => x,
            Err(e) => return e.to_errno(),
        };

        if b::of_device_is_compatible(node, c"xiaomi,chopin-infracfg-io".as_ptr()) != 0 {
            register_gates(pdev, base, &INFRA_GATES)
        } else if b::of_device_is_compatible(node, c"xiaomi,chopin-iic-wrap-c".as_ptr()) != 0 {
            register_gates(pdev, base, &WRAP_C_GATES)
        } else if b::of_device_is_compatible(node, c"xiaomi,chopin-iic-wrap-n".as_ptr()) != 0 {
            register_gates(pdev, base, &WRAP_N_GATES)
        } else if b::of_device_is_compatible(node, c"xiaomi,chopin-iic-wrap-s".as_ptr()) != 0 {
            let rc = register_iic_source(dev);
            if rc < 0 {
                return rc;
            }
            register_gates(pdev, base, &WRAP_S_GATES)
        } else if b::of_device_is_compatible(node, c"xiaomi,chopin-iic-wrap-e".as_ptr()) != 0 {
            register_gates(pdev, base, &WRAP_E_GATES)
        } else {
            -(b::ENODEV as i32)
        }
    }
}

unsafe fn register_gates<const N: usize>(
    pdev: *mut b::platform_device,
    base: *mut c_void,
    specs: &'static [GateSpec; N],
) -> i32 {
    unsafe {
        let dev = &raw mut (*pdev).dev;
        let n = specs.len();
        let gates = p::devm_kzalloc(dev, mem::size_of::<Gate>() * n, b::GFP_KERNEL).cast::<Gate>();
        if gates.is_null() {
            return -(b::ENOMEM as i32);
        }
        let provider =
            p::devm_kzalloc(dev, mem::size_of::<OneCell<N>>(), b::GFP_KERNEL).cast::<OneCell<N>>();
        if provider.is_null() {
            return -(b::ENOMEM as i32);
        }
        provider.write(OneCell::new());

        for (i, spec) in specs.iter().enumerate() {
            let g = &mut *gates.add(i);
            g.base = base;
            g.spec = spec;
            let (parent_names, num_parents) = match spec.parent {
                Some(parent) => {
                    g.parent_ptr = parent.as_ptr();
                    (&raw const g.parent_ptr, 1u8)
                }
                None => (ptr::null(), 0u8),
            };
            g.init = clk_init_data {
                name: spec.name.as_ptr(),
                ops: &GATE_OPS,
                parent_names,
                parent_data: ptr::null(),
                parent_hws: ptr::null_mut(),
                num_parents,
                flags: spec.flags,
            };
            g.hw = clk_hw {
                core: ptr::null_mut(),
                clk: ptr::null_mut(),
                init: &raw const g.init,
            };
            let rc = clk::devm_clk_hw_register(dev, &raw mut g.hw);
            if rc < 0 {
                return rc;
            }
            if let Err(rc) = (*provider).set(i, &raw mut g.hw) {
                return rc;
            }
        }

        let data = (*provider).as_data_ptr();
        let rc = clk::devm_of_clk_add_hw_provider(dev, Some(clk::of_clk_hw_onecell_get), data);
        if rc < 0 {
            return rc;
        }
        p::platform_set_drvdata(pdev, data);
        0
    }
}

impl kernel::Module for ChopinClk {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            error::to_result(DRIVER.register(
                owner.as_ptr(),
                c"chopin-infracfg-io",
                MATCHES.as_ptr(),
                probe,
                None,
            ))?;
        }
        Ok(Self)
    }
}

impl Drop for ChopinClk {
    fn drop(&mut self) {
        unsafe { DRIVER.unregister() };
    }
}
