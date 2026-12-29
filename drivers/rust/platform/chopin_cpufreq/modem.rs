// SPDX-License-Identifier: GPL-2.0-only
//! Compatibility exports for the modem driver.
use crate::{hw_traits::HwError, with_live};
use core::sync::atomic::{AtomicBool, Ordering};
use kernel::prelude::*;

// CCCI can prepare runtime data while holding a spinlock. The RTC
// oscillator population is a board property. Publish the probe snapshot
// without exposing a devres pointer, the DVFS mutex or a sleeping regmap.
static CRYSTAL_PRESENT: AtomicBool = AtomicBool::new(true);

pub(super) fn set_crystal(present: bool) {
    CRYSTAL_PRESENT.store(present, Ordering::Release);
}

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
    CRYSTAL_PRESENT.load(Ordering::Acquire)
}
