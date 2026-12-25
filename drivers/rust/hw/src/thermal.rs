// SPDX-License-Identifier: GPL-2.0-only
//! Chopin ThermalHAL zone aggregation, cooling state and CPU limit policy.
#![forbid(unsafe_code)]

use crate::hw_traits::{HwError, HwResult};
use core::{
    ffi::CStr,
    sync::atomic::{AtomicBool, Ordering},
};

/// Stock 4.14 cooling device registration order, including the HAL's cpu00..33.
pub const COOLING_DEVICES: [&CStr; 88] = [
    c"mtktsbattery-sysrst",
    c"mtk-cl-cam00",
    c"mtk-cl-cam01",
    c"mtk-cl-cam02",
    c"mtk-cl-cam-urgent",
    c"mtk-cl-kshutdown00",
    c"mtk-cl-kshutdown01",
    c"mtk-cl-kshutdown02",
    c"mtk-cl-kshutdown03",
    c"mtk-cl-kshutdown04",
    c"mtk-cl-kshutdown05",
    c"mtk-cl-kshutdown06",
    c"mtk-cl-kshutdown07",
    c"mtk-cl-shutdown00",
    c"mtk-cl-shutdown01",
    c"mtk-cl-shutdown02",
    c"mtktsbuck-sysrst",
    c"mtktsAP-sysrst",
    c"mt6359dcxo-sysrst",
    c"mt6359tsx-sysrst",
    c"mt6359vcore-sysrst",
    c"mt6359vgpu-sysrst",
    c"mt6359vproc-sysrst",
    c"mtktscharger-sysrst",
    c"tzimgs0-sysrst",
    c"tzimgs1-sysrst",
    c"tzimgs2-sysrst",
    c"tzimgs3-sysrst",
    c"tzimgs4-sysrst",
    c"tzimgs5-sysrst",
    c"mtktspmic-sysrst",
    c"mtktswmt-sysrst",
    c"mtktswmt-pa1",
    c"mtktswmt-pa2",
    c"cpu_adaptive_0",
    c"cpu_adaptive_1",
    c"cpu_adaptive_2",
    c"cpu00",
    c"cpu01",
    c"cpu02",
    c"cpu03",
    c"cpu04",
    c"cpu05",
    c"cpu06",
    c"cpu07",
    c"cpu08",
    c"cpu09",
    c"cpu10",
    c"cpu11",
    c"cpu12",
    c"cpu13",
    c"cpu14",
    c"cpu15",
    c"cpu16",
    c"cpu17",
    c"cpu18",
    c"cpu19",
    c"cpu20",
    c"cpu21",
    c"cpu22",
    c"cpu23",
    c"cpu24",
    c"cpu25",
    c"cpu26",
    c"cpu27",
    c"cpu28",
    c"cpu29",
    c"cpu30",
    c"cpu31",
    c"cpu32",
    c"cpu33",
    c"mtktscpu-sysrst",
    c"mtk-cl-mutt00",
    c"mtk-cl-mutt01",
    c"mtk-cl-mutt02",
    c"mtk-cl-mutt03",
    c"mtk-cl-mutt04",
    c"mtk-cl-mutt05",
    c"mtk-cl-mutt06",
    c"mtk-cl-mutt07",
    c"mtk-cl-noIMS",
    c"mtk-cl-mdoff",
    c"mtk-cl-adp-mutt",
    c"mtk-cl-tx-pwr00-nr",
    c"mtk-cl-tx-pwr01-nr",
    c"mtk-cl-tx-pwr02-nr",
    c"mtk-cl-scg-off",
    c"mtktspa-sysrst",
];

/// Each stock compatibility device carries its own binary HAL request.
/// The names alone do not authorize hardware shutdown or modem commands.
#[derive(Default)]
pub struct CoolingState(AtomicBool);

impl CoolingState {
    /// Idle until requested.
    pub const fn new() -> Self {
        Self(AtomicBool::new(false))
    }
    /// Current requested state.
    pub fn get(&self) -> usize {
        self.0.load(Ordering::Acquire) as usize
    }
    /// Validate before updating the observable state.
    pub fn set(&self, state: usize) -> HwResult {
        if state > 1 {
            return Err(HwError::Invalid);
        }
        self.0.store(state != 0, Ordering::Release);
        Ok(())
    }
}

const LVTS: [&CStr; 8] = [
    c"lvts-big0",
    c"lvts-big1",
    c"lvts-big2",
    c"lvts-big3",
    c"lvts-little0",
    c"lvts-little1",
    c"lvts-little2",
    c"lvts-little3",
];

/// CPU die feedback only. Never use a skin/default sample to lift a die cap.
pub fn peak(mut read: impl FnMut(&'static CStr) -> Option<i32>) -> Option<i32> {
    LVTS.into_iter()
        .filter_map(&mut read)
        .filter(|&mc| mc >= 0)
        .max()
}

/// Virtual CPU zone in millidegrees Celsius.
pub fn mtktscpu(mut read: impl FnMut(&'static CStr) -> Option<i32>) -> i32 {
    peak(&mut read)
        .or_else(|| read(c"mtktsAP").filter(|&t| t >= 0))
        .unwrap_or(35000)
}

/// Virtual battery zone, using the charger thermistor if the battery is absent.
pub fn mtktsbattery(mut read: impl FnMut(&'static CStr) -> Option<i32>) -> i32 {
    read(c"battery")
        .filter(|&t| t >= 0)
        .or_else(|| read(c"charger_therm").filter(|&t| t >= 0))
        .unwrap_or(30000)
}

// BIG and PRIME share an upper bound. cpufreq rounds down to each cluster's
// OPP. Step down immediately; release one step per sample with 2 C hysteresis.
const STEPS: [(i32, i32); 5] = [
    (82000, 2200000),
    (86000, 1985000),
    (90000, 1740000),
    (94000, 1451000),
    (98000, 1162000),
];

#[derive(Clone, Copy)]
struct Limit {
    requested: i32,
    // A failed cpufreq transition can still latch its vote. None forces a
    // retry even when the next sample has returned to the previous step.
    applied: Option<i32>,
}

impl Limit {
    fn effective(&self, thermal: i32) -> i32 {
        match (self.requested, thermal) {
            (user, cap) if cap <= 0 => user,
            (user, _) if user <= 0 => thermal,
            (user, cap) => user.min(cap),
        }
    }
}

/// Merge per-cluster userspace requests with the die safety limits.
pub struct Policy {
    limits: [Limit; 3],
    step: usize,
}

impl Default for Policy {
    fn default() -> Self {
        Self {
            limits: [Limit {
                requested: -1,
                applied: Some(-1),
            }; 3],
            step: 0,
        }
    }
}

impl Policy {
    fn thermal(&self) -> i32 {
        self.step
            .checked_sub(1)
            .and_then(|i| STEPS.get(i))
            .map_or(-1, |v| v.1)
    }

    /// Send an explicit `cpuN max_khz` request; commit only on success.
    pub fn request(
        &mut self,
        input: &[u8],
        mut send: impl FnMut(i32, i32) -> HwResult,
    ) -> HwResult {
        if input.is_empty() || input.len() > 63 {
            return Err(HwError::Invalid);
        }
        let mut fields = input
            .split(u8::is_ascii_whitespace)
            .filter(|s| !s.is_empty());
        let cpu = fields
            .next()
            .and_then(|s| s.strip_prefix(b"cpu"))
            .ok_or(HwError::Invalid)?;
        let cluster = match integer(cpu)? {
            0..=3 => 0,
            4..=6 => 1,
            7 => 2,
            _ => return Err(HwError::Invalid),
        };
        let requested = integer(fields.next().ok_or(HwError::Invalid)?)?;
        if requested < -1 || fields.next().is_some() {
            return Err(HwError::Invalid);
        }
        let thermal = if cluster == 0 { -1 } else { self.thermal() };
        let slot = &mut self.limits[cluster as usize];
        slot.applied = None;
        let mut next = Limit {
            requested,
            applied: None,
        };
        let cap = next.effective(thermal);
        send(cluster, cap)?;
        next.applied = Some(cap);
        *slot = next;
        Ok(())
    }

    /// Hold the previous step on missing feedback. Retry unacknowledged
    /// cluster changes independently. Return the next sampling delay in ms.
    pub fn sample(&mut self, peak: Option<i32>, mut send: impl FnMut(i32, i32) -> HwResult) -> u32 {
        if let Some(mc) = peak {
            let want = STEPS
                .iter()
                .take_while(|(threshold, _)| mc >= *threshold)
                .count();
            if want > self.step {
                self.step = want;
            } else if want < self.step
                && STEPS
                    .get(self.step.saturating_sub(1))
                    .is_some_and(|s| mc < s.0.saturating_sub(2000))
            {
                self.step -= 1;
            }
        }
        let thermal = self.thermal();
        let mut pending = false;
        for (idx, limit) in self.limits.iter_mut().enumerate() {
            let cap = limit.effective(if idx == 0 { -1 } else { thermal });
            if Some(cap) != limit.applied {
                if send(idx as i32, cap).is_ok() {
                    limit.applied = Some(cap);
                } else {
                    limit.applied = None;
                    pending = true;
                }
            }
        }
        if self.step > 0 || pending || peak.is_some_and(|mc| mc >= 80000) {
            100
        } else if peak.is_none_or(|mc| mc >= 65000) {
            500
        } else {
            2000
        }
    }

    /// Withdraw this provider's active votes after draining the sampler.
    pub fn release(&mut self, mut send: impl FnMut(i32, i32) -> HwResult) -> HwResult {
        let mut result = Ok(());
        for (idx, limit) in self.limits.iter_mut().enumerate() {
            if limit.applied.is_none_or(|v| v > 0) {
                match send(idx as i32, -1) {
                    Ok(()) => limit.applied = Some(-1),
                    Err(e) => result = Err(e),
                }
            }
        }
        result
    }
}

/// Decimal sysfs input with Linux-style optional sign and whitespace.
pub fn integer(input: &[u8]) -> HwResult<i32> {
    if input.len() > 32 {
        return Err(HwError::Invalid);
    }
    let (negative, digits) = match input.trim_ascii() {
        [b'-', rest @ ..] => (true, rest),
        [b'+', rest @ ..] => (false, rest),
        digits => (false, digits),
    };
    if digits.is_empty() {
        return Err(HwError::Invalid);
    }
    digits.iter().try_fold(0i32, |value, &byte| {
        if !byte.is_ascii_digit() {
            return Err(HwError::Invalid);
        }
        let digit = i32::from(byte - b'0');
        value
            .checked_mul(10)
            .and_then(|v| v.checked_add(if negative { -digit } else { digit }))
            .ok_or(HwError::Invalid)
    })
}

/// Bounded text attributes, including the last accepted CPU request.
pub struct Text<const N: usize> {
    bytes: [u8; N],
    len: usize,
}

impl<const N: usize> Default for Text<N> {
    fn default() -> Self {
        Self {
            bytes: [0; N],
            len: 0,
        }
    }
}

impl<const N: usize> Text<N> {
    /// Preserve at most N bytes and stop at the first NUL.
    pub fn set(&mut self, bytes: &[u8]) {
        self.len = 0;
        for (slot, &ch) in self.bytes.iter_mut().zip(bytes) {
            if ch == 0 {
                break;
            }
            *slot = ch;
            self.len += 1;
        }
    }

    /// Stored content excluding padding.
    pub fn get(&self) -> &[u8] {
        self.bytes.get(..self.len).unwrap_or_default()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{hw_traits::Mmio, mock::MockMmio};
    use std::{collections::BTreeSet, format, vec::Vec};

    #[test]
    fn all_hal_names_are_distinct_and_cpu_indices_match() {
        let names: BTreeSet<_> = COOLING_DEVICES.into_iter().collect();
        assert_eq!(names.len(), 88);
        assert_eq!(COOLING_DEVICES[0], c"mtktsbattery-sysrst");
        assert_eq!(COOLING_DEVICES[87], c"mtktspa-sysrst");
        for i in 0..34 {
            assert_eq!(
                COOLING_DEVICES[37 + i].to_bytes(),
                format!("cpu{i:02}").as_bytes()
            );
        }
    }

    #[test]
    fn independent_cooling_requests_reject_invalid_transitions() {
        let a = CoolingState::new();
        let b = CoolingState::new();
        a.set(1).unwrap();
        assert_eq!(a.set(2), Err(HwError::Invalid));
        assert_eq!((a.get(), b.get()), (1, 0));
        a.set(0).unwrap();
        assert_eq!(a.get(), 0);
    }

    #[test]
    fn hottest_of_eight_valid_lvts_samples_then_fallbacks() {
        let mut die = MockMmio::default();
        for (i, v) in [42000, 41000, 56000, 0, 63000, 72000, 55000, 62000]
            .into_iter()
            .enumerate()
        {
            die.regs.insert(i, v);
        }
        die.script(3, [Err(HwError::Io)]);
        let mc = mtktscpu(|name| {
            let i = LVTS.iter().position(|&n| n == name)?;
            die.read32(i).ok().map(|v| v as i32)
        });
        assert_eq!((mc, die.log.len()), (72000, 8));
        assert_eq!(
            mtktscpu(|name| (name == c"mtktsAP").then_some(39000)),
            39000
        );
        assert_eq!(mtktscpu(|_| None), 35000);
        assert_eq!(
            mtktsbattery(|n| Some(if n == c"battery" { 31000 } else { 50000 })),
            31000
        );
        assert_eq!(
            mtktsbattery(|n| (n == c"charger_therm").then_some(47000)),
            47000
        );
        assert_eq!(mtktsbattery(|_| None), 30000);
    }

    #[test]
    fn thresholds_hold_on_missing_feedback_and_relax_one_step_at_a_time() {
        let mut p = Policy::default();
        assert_eq!(p.sample(Some(81999), |_, _| panic!()), 100);
        for (mc, cap) in [
            (82000, 2200000),
            (86000, 1985000),
            (90000, 1740000),
            (94000, 1451000),
            (98000, 1162000),
        ] {
            let mut log = Vec::new();
            assert_eq!(
                p.sample(Some(mc), |i, v| {
                    log.push((i, v));
                    Ok(())
                }),
                100
            );
            assert_eq!(log, [(1, cap), (2, cap)]);
        }
        p.sample(None, |_, _| panic!());
        p.sample(Some(96000), |_, _| panic!());
        for cap in [1451000, 1740000, 1985000, 2200000, -1] {
            p.sample(Some(60000), |_, v| {
                assert_eq!(v, cap);
                Ok(())
            });
            assert_eq!(p.thermal(), cap);
        }
        assert_eq!(p.sample(Some(60000), |_, _| panic!()), 2000);
    }

    #[test]
    fn manual_caps_survive_sampling_and_failed_cluster_votes_retry() {
        let mut p = Policy::default();
        let mut log = Vec::new();
        p.request(b"cpu4 1050000\n", |i, v| {
            log.push((i, v));
            Ok(())
        })
        .unwrap();
        p.sample(Some(99000), |i, v| {
            log.push((i, v));
            Err(HwError::Again)
        });
        p.sample(None, |i, v| {
            log.push((i, v));
            Ok(())
        });
        p.request(b"cpu6 -1", |i, v| {
            log.push((i, v));
            Ok(())
        })
        .unwrap();
        p.request(b"cpu3 1800000", |i, v| {
            log.push((i, v));
            Ok(())
        })
        .unwrap();
        assert_eq!(
            log,
            [
                (1, 1050000),
                (2, 1162000),
                (2, 1162000),
                (1, 1162000),
                (0, 1800000)
            ]
        );
        p.release(|i, v| {
            log.push((i, v));
            Ok(())
        })
        .unwrap();
        assert!(log.ends_with(&[(0, -1), (1, -1), (2, -1)]));
    }

    #[test]
    fn sysfs_limits_reject_partial_and_overflowing_commands() {
        let mut p = Policy::default();
        for input in [
            b"cpu8 1".as_slice(),
            b"cpu-1 1",
            b"cpu2 -2",
            b"cpu4 1 2",
            b"cpu4",
            b"cpu7 2147483648",
        ] {
            assert_eq!(p.request(input, |_, _| panic!()), Err(HwError::Invalid));
        }
        assert_eq!(
            p.request(b"cpu7 1000", |_, _| Err(HwError::Busy)),
            Err(HwError::Busy)
        );
        let mut retry = Vec::new();
        p.sample(Some(30000), |i, v| {
            retry.push((i, v));
            Ok(())
        });
        assert_eq!(retry, [(2, -1)]);
        assert_eq!(integer(b" -2147483648\n"), Ok(i32::MIN));
        let mut text = Text::<4>::default();
        text.set(b"hello");
        assert_eq!(text.get(), b"hell");
        text.set(b"x\0y");
        assert_eq!(text.get(), b"x");
    }
}
