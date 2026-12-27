// SPDX-License-Identifier: GPL-2.0-only
//! Chopin ThermalHAL zone aggregation, cooling state and CPU limit policy.
#![forbid(unsafe_code)]

use crate::hw_traits::{HwError, HwResult};
use crate::soc_thermal::{HYSTERESIS_MC, TRIP_MC};
use crate::THERMAL_98C;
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

/// CPU die feedback only. Never use a skin/default sample to lift a die cap.
pub fn peak(read: impl FnMut(&'static CStr) -> Option<i32>) -> Option<i32> {
    crate::soc_thermal::peak(read)
}

/// Virtual CPU zone in millidegrees Celsius.
pub fn mtktscpu(mut read: impl FnMut(&'static CStr) -> Option<i32>) -> i32 {
    virtual_cpu(peak(&mut read), read)
}

/// Apply fallbacks without sampling LVTS twice.
pub fn virtual_cpu(die: Option<i32>, mut read: impl FnMut(&'static CStr) -> Option<i32>) -> i32 {
    die.or_else(|| read(c"mtktsAP").filter(|&t| t >= 0))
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
// OPP. Step down immediately; release one step per sample with 3 C hysteresis.
const STEPS: &[(i32, i32)] = if THERMAL_98C {
    &[(TRIP_MC, 1_451_000)]
} else {
    &[
        (98000, 2354000),
        (101000, 2200000),
        (104000, 1985000),
        (107000, 1740000),
        (110000, 1451000),
    ]
};

/// The same chassis fallback as the board_sensor_temp sysfs attribute.
pub const CHASSIS_ZONE: &CStr = c"lcd_therm";

/// Millidegrees. Never use the virtual zone's synthetic fallback to relax caps.
#[derive(Clone, Copy, Default)]
pub struct Skin {
    board: Option<i32>,
    sensors: Option<i32>,
    scene: i32,
}

impl Skin {
    /// Sample chassis thermistor as fallback before `board_sensor_temp` arrives.
    /// Never include `mtktsAP`: it sits on the SoC (negative weight in
    /// `VIRTUAL-SENSOR`) and exceeds 40 C even at room-temperature idle.
    pub fn sensors(&mut self, mut read: impl FnMut(&'static CStr) -> Option<i32>) {
        self.sensors = read(CHASSIS_ZONE).filter(|&v| v > 0);
    }
    /// Retain the latest virtual board temperature in millidegrees Celsius.
    pub fn board(&mut self, mc: Option<i32>) {
        self.board = mc.filter(|&v| v > 0);
    }
    /// Select the Xiaomi thermal scene.
    pub fn scene(&mut self, scene: i32) {
        self.scene = scene;
    }
    fn cool_normal(self) -> bool {
        // Match `thermal-normal.conf` (`sconfig == 0`), where real skin
        // throttling starts at `VIRTUAL-SENSOR >= 39_000` mC.
        self.scene == 0 && self.board.or(self.sensors).is_some_and(|mc| mc < 39_000)
    }
}

#[derive(Clone, Copy)]
struct Limit {
    requested: i32,
    // A failed cpufreq transition can still latch its vote. None forces a
    // retry even when the next sample has returned to the previous step.
    applied: Option<i32>,
}

impl Limit {
    fn effective(&self, thermal: i32, cool_a78: bool) -> i32 {
        if THERMAL_98C {
            return thermal;
        }
        // Normal profile SS-CPU4/7 starts at 15 C. Its high-frequency
        // baseline is not a skin limit. Preserve the raw vote for hot entry.
        if cool_a78 && self.requested >= 1_985_000 {
            return thermal;
        }
        match (self.requested, thermal) {
            (user, cap) if cap <= 0 => user,
            (user, _) if user <= 0 => thermal,
            (user, cap) => user.min(cap),
        }
    }
}

/// Merge per-cluster userspace requests with the die safety limits.
pub struct Policy {
    /// Inputs for interpreting A78 userspace votes.
    pub skin: Skin,
    limits: [Limit; 3],
    step: usize,
}

impl Default for Policy {
    fn default() -> Self {
        Self {
            skin: Skin::default(),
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
        // Both HAL release spellings represent the same absent vote.
        let requested = if THERMAL_98C || requested == 0 {
            -1
        } else {
            requested
        };
        let thermal = if cluster == 0 { -1 } else { self.thermal() };
        let slot = &mut self.limits[cluster as usize];
        slot.applied = None;
        let mut next = Limit {
            requested,
            applied: None,
        };
        let cap = next.effective(thermal, cluster != 0 && self.skin.cool_normal());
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
                    .is_some_and(|s| mc < s.0.saturating_sub(HYSTERESIS_MC))
            {
                self.step -= 1;
            }
        }
        let pending = self.refresh(&mut send).is_err();
        if self.step > 0 || pending || peak.is_some_and(|mc| mc >= 80000) {
            100
        } else if peak.is_none_or(|mc| mc >= 65000) {
            500
        } else {
            2000
        }
    }

    /// Reevaluate retained votes immediately after board or scene changes.
    pub fn refresh(&mut self, mut send: impl FnMut(i32, i32) -> HwResult) -> HwResult {
        let thermal = self.thermal();
        let mut result = Ok(());
        for (idx, limit) in self.limits.iter_mut().enumerate() {
            let cap = limit.effective(
                if idx == 0 { -1 } else { thermal },
                idx != 0 && self.skin.cool_normal(),
            );
            if Some(cap) != limit.applied {
                if let Err(e) = send(idx as i32, cap) {
                    limit.applied = None;
                    result = Err(e);
                } else {
                    limit.applied = Some(cap);
                }
            }
        }
        result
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

pub use crate::hw_traits::integer;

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
    use crate::{hw_traits::Mmio, mock::MockMmio, soc_thermal::LVTS};
    use std::{collections::BTreeSet, format, vec::Vec};

    #[test]
    fn cpu_indices_use_the_sysfs_integer_parser() {
        let mut p = Policy::default();
        for (input, cluster) in [(b"cpu+4 0".as_slice(), 1), (b"cpu00 0", 0), (b"cpu-0 0", 0)] {
            p.request(input, |i, cap| {
                assert_eq!((i, cap), (cluster, -1));
                Ok(())
            })
            .unwrap();
        }
    }

    #[cfg(feature = "thermal_98c")]
    #[test]
    fn die_only_votes_ignore_skin_scene_and_hal() {
        let mut p = Policy::default();
        for (mc, delay) in [
            (None, 500),
            (Some(64_999), 2000),
            (Some(65_000), 500),
            (Some(79_999), 500),
            (Some(80_000), 100),
            (Some(97_999), 100),
        ] {
            assert_eq!(p.sample(mc, |_, _| panic!()), delay);
        }
        for cpu in 0..=7 {
            let cluster = match cpu {
                0..=3 => 0,
                4..=6 => 1,
                _ => 2,
            };
            p.request(format!("cpu{cpu} 800000").as_bytes(), |i, cap| {
                assert_eq!((i, cap), (cluster, -1));
                Ok(())
            })
            .unwrap();
        }
        assert!(p.limits.iter().all(|limit| limit.requested == -1));
        for input in [b"cpu8 1".as_slice(), b"cpu7 -2", b"cpu4 7 8"] {
            assert_eq!(p.request(input, |_, _| panic!()), Err(HwError::Invalid));
        }
        p.skin.sensors(|_| Some(65_000));
        p.skin.board(Some(60_000));
        p.skin.scene(2);
        p.refresh(|_, _| panic!()).unwrap();
        let mut log = Vec::new();
        let mut send = |i, v| {
            log.push((i, v));
            Ok(())
        };
        assert_eq!(p.sample(Some(98_000), &mut send), 100);
        assert_eq!(p.step, 1);
        p.skin.scene(0);
        p.skin.board(Some(30_000));
        p.refresh(|_, _| panic!()).unwrap();
        for cmd in [b"cpu4 -1".as_slice(), b"cpu7 1000", b"cpu0 1"] {
            p.request(cmd, &mut send).unwrap();
        }
        for mc in [Some(115_000), None, Some(95_000)] {
            assert_eq!(p.sample(mc, |_, _| panic!()), 100);
            assert_eq!(p.thermal(), 1_451_000);
        }
        p.sample(Some(94_999), &mut send);
        assert_eq!(p.step, 0);
        assert_eq!(
            log,
            [
                (1, 1_451_000),
                (2, 1_451_000),
                (1, 1_451_000),
                (2, 1_451_000),
                (0, -1),
                (1, -1),
                (2, -1)
            ]
        );
        p.release(|_, _| panic!()).unwrap();
    }

    #[cfg(feature = "thermal_98c")]
    #[test]
    fn die_only_failed_votes_retry_and_teardown_withdraws_caps() {
        let mut p = Policy::default();
        let mut log = Vec::new();
        p.sample(Some(98_000), |i, cap| {
            log.push((i, cap));
            if i == 2 {
                Err(HwError::Again)
            } else {
                Ok(())
            }
        });
        p.sample(None, |i, cap| {
            log.push((i, cap));
            Ok(())
        });
        assert_eq!(log, [(1, 1_451_000), (2, 1_451_000), (2, 1_451_000)]);
        assert_eq!(p.sample(Some(60_000), |_, _| Err(HwError::Again)), 100);
        log.clear();
        assert_eq!(
            p.sample(None, |i, cap| {
                log.push((i, cap));
                Ok(())
            }),
            500
        );
        assert_eq!(log, [(1, -1), (2, -1)]);
        p.sample(Some(98_000), |_, _| Ok(()));
        log.clear();
        p.release(|i, cap| {
            log.push((i, cap));
            Ok(())
        })
        .unwrap();
        assert_eq!(log, [(1, -1), (2, -1)]);
        p.release(|_, _| panic!()).unwrap();
    }

    #[test]
    fn virtual_temps_are_snapshots() {
        use core::sync::atomic::AtomicI32;
        let cpu = AtomicI32::new(35000);
        let batt = AtomicI32::new(30000);
        let mut policy = Policy::default();
        for (live, ap, charger, expected) in [
            (None, None, None, (35000, 30000)),
            (Some(110000), None, Some(38000), (110000, 38000)),
            (None, Some(42000), None, (42000, 30000)),
        ] {
            let peak = peak(|_| live);
            let old = cpu.load(Ordering::Acquire);
            let next = virtual_cpu(peak, |_| ap);
            assert_eq!(cpu.load(Ordering::Acquire), old);
            cpu.store(next, Ordering::Release);
            batt.store(
                mtktsbattery(|zone| {
                    if zone == c"charger_therm" {
                        charger
                    } else {
                        None
                    }
                }),
                Ordering::Release,
            );
            assert_eq!(
                (cpu.load(Ordering::Acquire), batt.load(Ordering::Acquire)),
                expected
            );
            policy.sample(peak, |_, _| Ok(()));
        }
        assert_eq!(policy.thermal(), 1451000);
    }

    #[test]
    fn virtual_callbacks_never_take_zone_or_list_lock() {
        // Adjacency masks for list, completion and zone. Compute transitive closure.
        for mut graph in [[4u8, 0, 0], [2, 4, 0]] {
            for lookup in [false, true] {
                graph[2] = u8::from(lookup);
                for k in 0..3 {
                    for i in 0..3 {
                        if graph[i] & (1 << k) != 0 {
                            graph[i] |= graph[k];
                        }
                    }
                }
                assert_eq!(graph[0] & 1 != 0, lookup);
                assert_eq!(graph[2] == 0, !lookup);
            }
        }
    }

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

    #[cfg(not(feature = "thermal_98c"))]
    #[test]
    fn thresholds_hold_on_missing_feedback_and_relax_one_step_at_a_time() {
        let mut p = Policy::default();
        assert_eq!(p.sample(Some(97999), |_, _| panic!()), 100);
        for (mc, cap) in [
            (98000, 2354000),
            (101000, 2200000),
            (104000, 1985000),
            (107000, 1740000),
            (110000, 1451000),
        ] {
            p.sample(Some(mc - 1), |_, _| panic!());
            let mut log = Vec::new();
            assert_eq!(
                p.sample(Some(mc), |i, v| {
                    log.push((i, v));
                    Ok(())
                }),
                100
            );
            assert_eq!(log, [(1, cap), (2, cap)]);
            p.sample(Some(mc - 3000), |_, _| panic!());
        }
        p.sample(None, |_, _| panic!());
        p.sample(Some(107000), |_, _| panic!());
        for cap in [1740000, 1985000, 2200000, 2354000, -1] {
            p.sample(Some(60000), |_, v| {
                assert_eq!(v, cap);
                Ok(())
            });
            assert_eq!(p.thermal(), cap);
        }
        assert_eq!(p.sample(Some(60000), |_, _| panic!()), 2000);
    }

    #[cfg(not(feature = "thermal_98c"))]
    #[test]
    fn release_spellings_respect_active_step_and_hysteresis() {
        for release in [b"cpu4 0".as_slice(), b"cpu6 -1"] {
            let mut p = Policy::default();
            let mut votes = Vec::new();
            let mut send = |i, max| {
                votes.push((i, max));
                Ok(())
            };
            p.request(b"cpu4 1900000", &mut send).unwrap();
            p.request(release, &mut send).unwrap();
            p.sample(Some(98000), &mut send);
            p.request(b"cpu4 1800000", &mut send).unwrap();
            p.request(release, &mut send).unwrap();
            p.sample(Some(95000), |_, _| panic!());
            p.sample(Some(94999), &mut send);
            assert_eq!(
                votes,
                [
                    (1, 1900000),
                    (1, -1),
                    (1, 2354000),
                    (2, 2354000),
                    (1, 1800000),
                    (1, 2354000),
                    (1, -1),
                    (2, -1)
                ]
            );
        }
    }

    #[cfg(not(feature = "thermal_98c"))]
    #[test]
    fn manual_caps_survive_sampling_and_failed_cluster_votes_retry() {
        let mut p = Policy::default();
        let mut log = Vec::new();
        p.request(b"cpu4 1050000\n", |i, v| {
            log.push((i, v));
            Ok(())
        })
        .unwrap();
        p.sample(Some(112000), |i, v| {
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
                (2, 1451000),
                (2, 1451000),
                (1, 1451000),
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
    fn chassis_fallback_ignores_soc_heat_and_requires_valid_feedback() {
        let mut skin = Skin::default();
        for mc in [None, Some(0), Some(31_400), Some(38_999), Some(39_000)] {
            skin.sensors(|name| match name {
                n if n == c"lcd_therm" => mc,
                n if n == c"quiet_therm" => Some(40_662),
                _ => None,
            });
            assert_eq!(skin.cool_normal(), matches!(mc, Some(1..=38_999)));
        }
        skin.board(Some(31_400));
        assert!(skin.cool_normal());
        skin.board(None);
        assert!(!skin.cool_normal());
    }

    #[cfg(not(feature = "thermal_98c"))]
    #[test]
    fn cool_normal_only_suppresses_a78_baseline_and_reapplies_on_crossing() {
        let mut p = Policy::default();
        p.request(b"cpu7 2032000", |_, v| {
            assert_eq!(v, 2032000);
            Ok(())
        })
        .unwrap();
        p.skin.board(Some(37_999));
        p.refresh(|i, v| {
            assert_eq!((i, v), (2, -1));
            Ok(())
        })
        .unwrap();
        for (input, want) in [
            (b"cpu4 1985000", -1),
            (b"cpu6 1984999", 1984999),
            (b"cpu0 2000000", 2000000),
            (b"cpu4 2200000", -1),
        ] {
            p.request(input, |_, v| {
                assert_eq!(v, want);
                Ok(())
            })
            .unwrap();
        }
        // Warm lcd_therm must not override a cool VIRTUAL-SENSOR board reading.
        p.skin.board(Some(38_999));
        p.skin
            .sensors(|n| Some(if n == c"lcd_therm" { 40_662 } else { 43_033 }));
        p.refresh(|_, _| panic!("cool VIRTUAL-SENSOR must not cap"))
            .unwrap();
        let mut log = Vec::new();
        let mut record = |i, v| {
            log.push((i, v));
            Ok(())
        };
        // Crossing 39 C on VIRTUAL-SENSOR immediately restores the held votes.
        p.skin.board(Some(39_000));
        p.refresh(&mut record).unwrap();
        // Clearing board falls back to lcd_therm (< 39 C unlocks, >= 39 C caps).
        p.skin.board(None);
        p.skin
            .sensors(|n| Some(if n == c"lcd_therm" { 35_000 } else { 45_000 }));
        p.refresh(&mut record).unwrap();
        p.skin.scene(1);
        p.refresh(&mut record).unwrap();
        p.skin.scene(0);
        p.sample(Some(111000), &mut record);
        assert_eq!(
            log,
            [
                (1, 2200000),
                (2, 2032000),
                (1, -1),
                (2, -1),
                (1, 2200000),
                (2, 2032000),
                (1, 1451000),
                (2, 1451000)
            ]
        );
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
