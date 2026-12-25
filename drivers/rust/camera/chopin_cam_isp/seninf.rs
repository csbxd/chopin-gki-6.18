// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 sensor discovery. All clock votes are serialized by LOCK.
use super::*;

unsafe extern "C" {
    fn chopin_cam_sensor_mclk_set(slot: u32, on: bool, rate_hz: u32) -> i32;
}

unsafe fn mclk(st: &mut Locked, slot: u32, on: bool, hz: u32) -> Ret {
    unsafe {
        let bit = 1u32 << slot;
        if ((st.mclks & bit) != 0) == on {
            return Ok(());
        }
        check(chopin_cam_sensor_mclk_set(slot, on, hz))?;
        st.mclks ^= bit;
        Ok(())
    }
}

pub(super) unsafe fn stop(st: &mut Locked) {
    unsafe {
        for slot in 0..4 {
            if let Err(e) = mclk(st, slot, false, 24_000_000) {
                pr_warn!("seninf: failed to release MCLK {} ({})\n", slot, e);
            }
        }
        power::put(st);
    }
}

pub(super) unsafe fn ioctl(st: &mut Locked, nr: u32, arg: usize) -> Ret {
    unsafe {
        match nr {
            40 => put(arg, &SEN_RANGES),
            60 => {
                let (slot, on, hz) = sen_mclk(words::<3>(arg)?).ok_or(INVALID)?;
                mclk(st, slot, on, hz)
            }
            100 => {
                // Little-endian isp_rates: u8 count, three zero bytes and ten u32 MHz.
                let mut rates = [0u32; 11];
                rates[0] = 1;
                rates[1] = power::isp_level_mhz()?;
                put(arg, &rates)
            }
            105 => put(arg, &power::isp_level_mhz()?),
            _ => Err(NOTTY),
        }
    }
}
