// SPDX-License-Identifier: GPL-2.0-only
//! Compatibility exports for the modem driver.
use crate::{cpufreq::ModemPower, hw_traits::HwError, with_live};
use kernel::prelude::*;

/// Restore the immutable MT6315 S3 and MT6359P defaults recorded at probe.
#[no_mangle]
pub(crate) extern "C" fn chopin_vmd1_pmic_restore() {
    match with_live(|ctl| ctl.modem.restore(&mut ctl.bus, &mut ctl.pmic)) {
        Ok(()) | Err(HwError::NoDev) => (),
        Err(err) => pr_err!("VMD1 restore failed: {}\n", err.to_errno()),
    }
}

/// Preserve the modem ABI's conservative fallback during probe and teardown.
#[no_mangle]
pub(crate) extern "C" fn chopin_md_crystal_present() -> bool {
    with_live(|ctl| Ok(ModemPower::crystal_present(&mut ctl.pmic))).unwrap_or(true)
}
