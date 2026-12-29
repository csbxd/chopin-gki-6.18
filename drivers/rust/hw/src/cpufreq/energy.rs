// SPDX-License-Identifier: GPL-2.0-only
//! Per-core EM for the characterized 26G26G board, in microwatts.
//!
//! Linux caches EM at registration. Use nominal OPP votes, independent of
//! transient voltage margins or a higher vote from a shared-rail peer.
//! CCI and shared supplies must not be charged once per CPU.
#![forbid(unsafe_code)]

use super::{nominal_selector, Cluster, CPU_CEILING, CPU_MIN};
use crate::hw_traits::{HwError, HwResult};

// MT6893 UPOWER l/bl/b_26G26G, ascending OPP order. Each pair is the
// reference voltage in 6.25 mV steps and dynamic power at that voltage.
// scripts/parity/energy_opp.py checks both tables against the 4.14 sources.
#[rustfmt::skip]
const REFERENCE: [[(u8, u32); 16]; 3] = [
    [
        (104, 14987), (104, 17984), (107, 21416), (110, 25149),
        (114, 30613), (117, 35090), (120, 39906), (123, 44917),
        (130, 57055), (134, 64626), (138, 72657), (141, 78864),
        (145, 87149), (149, 95757), (152, 102413), (160, 120926),
    ],
    [
        (104, 55814), (104, 89404), (111, 131234), (116, 166204),
        (120, 196399), (126, 246482), (130, 283405), (133, 312760),
        (135, 338836), (139, 380067), (143, 423468), (147, 471982),
        (155, 567591), (160, 646914), (165, 732694), (168, 787757),
    ],
    [
        (104, 112299), (111, 178784), (116, 234154), (120, 282245),
        (124, 326244), (128, 373789), (133, 440571), (137, 493756),
        (140, 533381), (144, 593088), (148, 650006), (151, 700686),
        (157, 809180), (161, 894747), (165, 986162), (168, 1051050),
    ],
];

// Stock SPOWER at the UPOWER default of 45 C, 550..900 mV in 50 mV steps.
// The 4/3/1 core counts enter only the fuse calibration at 900 mV, 30 C.
// Retain mt_spower_get_leakage_uW precision through interpolation.
const LEAKAGE: [[u32; 8]; 3] = [
    [4904, 5610, 6326, 7132, 8108, 9176, 10340, 11760],
    [17779, 20053, 22610, 25502, 28763, 32436, 36585, 41259],
    [38180, 42675, 47703, 53318, 59599, 66612, 74457, 83220],
];

fn power(c: Cluster, index: usize, selector: u8) -> HwResult<u32> {
    if !(CPU_MIN..=CPU_CEILING).contains(&selector) {
        return Err(HwError::Range);
    }
    let &(reference, dynamic) = REFERENCE[c as usize].get(index).ok_or(HwError::Invalid)?;
    // At a fixed frequency P_dyn scales as V^2. No intermediate rounding.
    let v = u64::from(selector);
    let base = u64::from(reference);
    let scaled = (u64::from(dynamic) * v * v)
        .checked_div(base * base)
        .ok_or(HwError::Invalid)?;

    // The SPOWER query truncates the rail voltage to whole millivolts.
    let mv = v * 6250 / 1000;
    let i = mv.checked_sub(550).ok_or(HwError::Range)? / 50;
    let Some(&[lo, hi, ..]) = LEAKAGE[c as usize].get(i as usize..) else {
        return Err(HwError::Range);
    };
    let weight = mv % 50;
    let leakage = (u64::from(lo) * (50 - weight) + u64::from(hi) * weight) / 50;
    match scaled + leakage {
        uw @ 1..=64_000_000 => Ok(uw as u32), // Linux EM_MAX_POWER
        _ => Err(HwError::Range),
    }
}

/// First CPU OPP at or above the requested kHz, and its active power in µW.
pub fn active_power(c: Cluster, lower: usize) -> HwResult<(u32, u32)> {
    let (index, opp) = c
        .table()
        .iter()
        .enumerate()
        .find(|(_, opp)| opp.khz as usize >= lower)
        .ok_or(HwError::Invalid)?;
    Ok((opp.khz, power(c, index, nominal_selector(c, index))?))
}

/// Reject a malformed or non-monotonic model before publishing any states.
pub fn valid_energy(c: Cluster) -> bool {
    let mut last = (0, 0);
    for (index, opp) in c.table().iter().enumerate() {
        let Ok(uw) = power(c, index, nominal_selector(c, index)) else {
            return false;
        };
        if opp.khz <= last.0 || uw <= last.1 {
            return false;
        }
        last = (opp.khz, uw);
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stock_per_core_power_keeps_sub_mw_precision() {
        // UPOWER dynamic values plus the original SPOWER C lookup at 45 C.
        assert_eq!(power(Cluster::Little, 0, 89), Ok(15963));
        assert_eq!(power(Cluster::Little, 6, 101), Ok(34322));
        assert_eq!(power(Cluster::Big, 0, 89), Ok(58925));
        assert_eq!(power(Cluster::Big, 15, 142), Ok(602838));
        assert_eq!(power(Cluster::Prime, 0, 89), Ok(120960));
        assert_eq!(power(Cluster::Prime, 15, 142), Ok(831839));
        assert_eq!(power(Cluster::Big, 16, 89), Err(HwError::Invalid));
        assert_eq!(power(Cluster::Little, 0, CPU_MIN - 1), Err(HwError::Range));
        assert_eq!(
            power(Cluster::Prime, 0, CPU_CEILING + 1),
            Err(HwError::Range)
        );
    }

    #[test]
    fn schedutil_low_load_states_survive_capacity_normalization() {
        // Mirror Linux 6.18 em_compute_costs(). An equal or lower cost
        // at any faster frequency makes the slower OPP inefficient.
        for (c, capacity, expected) in [
            (Cluster::Little, 241u64, 1u16),
            (Cluster::Big, 917, 1),
            (Cluster::Prime, 1024, 0),
        ] {
            let max = u64::from(c.table()[15].khz);
            let mut best = u64::MAX;
            let mut skipped = 0;
            for (i, opp) in c.table().iter().enumerate().rev() {
                let (_, uw) = active_power(c, opp.khz as usize).unwrap();
                let perf = capacity * u64::from(opp.khz) / max;
                let cost = 10 * u64::from(uw) / perf;
                if cost >= best {
                    skipped |= 1 << i;
                } else {
                    best = cost;
                }
            }
            assert_eq!(skipped, expected);
        }
    }

    #[test]
    fn nominal_model_enumerates_exactly_sixteen_increasing_states() {
        for c in [Cluster::Little, Cluster::Big, Cluster::Prime] {
            assert!(valid_energy(c));
            let mut lower = 0;
            for (index, opp) in c.table().iter().enumerate() {
                let uw = power(c, index, nominal_selector(c, index)).unwrap();
                assert_eq!(active_power(c, lower), Ok((opp.khz, uw)));
                assert_eq!(active_power(c, opp.khz as usize), Ok((opp.khz, uw)));
                lower = opp.khz as usize + 1;
            }
            assert_eq!(active_power(c, lower), Err(HwError::Invalid));
            assert_eq!(active_power(c, usize::MAX), Err(HwError::Invalid));
        }
    }
}
