// SPDX-License-Identifier: GPL-2.0-only
//! Map the MT6893 power, clock and interconnect resources at probe.
use crate::{
    ffi::Wait,
    kmi::{io::MmioRegion, platform},
    mfg::{Banks, Mfg},
    opp::Rail,
};
use kernel::{
    bindings as b,
    error::{from_err_ptr, Result},
    prelude::*,
};

pub(crate) type Controller = Mfg<MmioRegion<'static>, Rail, Wait>;

/// SAFETY: store only in the bound device; remove drains users before devres.
pub(crate) unsafe fn bind(pd: *mut b::platform_device) -> Result<Controller> {
    unsafe {
        let dev = &raw mut (*pd).dev;
        let res = platform::platform_get_resource(pd, b::IORESOURCE_MEM, 0);
        if res.is_null() || (*res).start != 0x13fb_f000 || (*res).end != 0x13fb_ffff {
            return Err(EINVAL);
        }
        let base = from_err_ptr(platform::devm_platform_ioremap_resource(pd, 0))?;
        let map = |addr: usize, size: usize| {
            let ptr = b::devm_ioremap(dev, addr as _, size as _);
            if ptr.is_null() {
                return Err(ENOMEM);
            }
            Ok(MmioRegion::new(ptr, size))
        };
        let banks = Banks {
            base: MmioRegion::new(base, 0x1000),
            spm: map(0x1000_6000, 0x1000)?,
            infra: map(0x1000_1000, 0x1000)?,
            top: map(0x1000_0000, 0x100)?,
            ap: map(0x1000_c000, 0xe00)?,
            fh: map(0x1000_ce00, 0x200)?,
        };
        Ok(Mfg::new(
            banks,
            Rail::get(dev, c"core")?,
            Rail::get(dev, c"sram")?,
            Wait,
        ))
    }
}
