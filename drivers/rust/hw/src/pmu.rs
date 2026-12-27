// SPDX-License-Identifier: GPL-2.0-only
//! K10A MT6360 power paths, Xiaomi adapter transactions and dual-channel FLED.
#![forbid(unsafe_code)]
use crate::hw_traits::{Delay, I2cBus};
use crate::soc_thermal::{HYSTERESIS_MC, TRIP_MC};
use crate::THERMAL_98C;

const RELEASE_MC: i32 = TRIP_MC - HYSTERESIS_MC;

fn thermal_level(level: usize) -> usize {
    if THERMAL_98C {
        0
    } else {
        level
    }
}

pub type Io<T = ()> = Result<T, i32>;
pub const PMU: u16 = 0x34;
pub const XM: u16 = 0x35;
const ENODEV: i32 = -19;
const EINVAL: i32 = -22;
const EIO: i32 = -5;
const EBUSY: i32 = -16;
const ESTALE: i32 = -116;
fn check(rc: i32) -> Io {
    if rc < 0 {
        Err(rc)
    } else {
        Ok(())
    }
}

/// GPIO25 belongs to the PMU, never the optional XMUSB350. Quiesce its
/// threaded handler before blocking transfers, and reopen the bus before
/// unmasking. The controller's separate wake mask stays armed throughout.
pub trait ClientPower {
    fn irq_enabled(&self, enabled: bool);
    fn block_bus(&self, blocked: bool);
    fn poll_now(&self);
}
pub fn suspend(client: &impl ClientPower, addr: u16) {
    if addr == PMU {
        client.irq_enabled(false)
    }
    client.block_bus(true);
}
pub fn resume(client: &impl ClientPower, addr: u16) {
    client.block_bus(false);
    if addr == PMU {
        client.irq_enabled(true)
    }
    client.poll_now();
}

pub mod policy {
    //! K10A chopin-mt6891.dtsi, charger_ares/mtk_charger.c and ti_ares/pd_policy_manager.c.
    //! Keep fractional mA votes in microamps until the hardware conversion.

    use super::{thermal_level, RELEASE_MC, THERMAL_98C, TRIP_MC};

    pub const PD: [i32; 16] = [
        12400, 11000, 10000, 8000, 7000, 6000, 5500, 5000, 4200, 3000, 2500, 1500, 1000, 800, 500,
        100,
    ];
    pub const DCP: [i32; 16] = [
        1600, 1600, 1600, 1600, 1600, 1600, 1600, 1600, 1600, 1600, 1600, 1600, 1500, 1400, 1200,
        1000,
    ];
    pub const QC2: [i32; 16] = [
        1500, 1500, 1500, 1500, 1500, 1500, 1400, 1300, 1200, 1100, 1000, 900, 800, 700, 600, 500,
    ];
    const QC3_PLUS: [i32; 16] = [
        4500, 4200, 4000, 3800, 3600, 3400, 3200, 3100, 3000, 2800, 2600, 2400, 2200, 2000, 1000,
        700,
    ];
    const QC3: [i32; 16] = [
        3500, 3500, 3500, 3400, 3300, 3300, 3200, 3100, 3000, 2800, 2600, 2400, 2200, 2000, 1000,
        700,
    ];
    const QC3_CLASS_B: [i32; 16] = [
        5400, 5100, 4700, 4300, 4000, 3600, 3400, 3400, 3400, 3200, 2500, 2200, 2000, 1300, 1000,
        700,
    ];

    // XMUSB350 CHGT codes: QC2 votes on input; QC3/3+ vote on battery current.
    pub fn qc_limits(kind: u8, level: usize) -> (i32, i32) {
        let table = match kind {
            7 | 10 => QC3,
            8 | 9 => QC3_PLUS,
            11 => QC3_CLASS_B,
            _ => return (QC2.get(level).copied().unwrap_or(0), 2500),
        };
        (1500, table.get(level).copied().unwrap_or(0).min(3000))
    }

    #[derive(Default, PartialEq, Copy, Clone)]
    enum Zone {
        Cold,
        Minus,
        Zero,
        Five,
        Ten,
        #[default]
        Normal,
        Warm,
        Hot,
    }

    #[derive(Default)]
    pub struct Policy {
        zone: Zone,
        pub(super) soc_hot: bool,
        subzero: i32,
        step: u8,
        vote: i32,
        next_step: u64,
        ffc_low: bool,
        ffc_blocked: bool,
        pps_blocked: bool,
        pub single: bool,
        low: u8,
        taper: u8,
        near_cv: u8,
        pump_vote: i32,
        done: bool,
    }

    #[derive(Debug, Copy, Clone)]
    pub struct Limits {
        pub fcc: i32,
        pub cv: i32,
        pub ieoc: i32,
        pub ffc: bool,
        pub pump_cv: i32,
        pub dual: bool,
        pub direct: bool,
        pub pump_fcc: i32,
    }

    #[derive(Default, Copy, Clone)]
    pub struct Sample {
        pub mv: i32,
        pub temp: i32,
        pub soc_temp_mc: Option<i32>,
        pub soc: i32,
        pub cycles: i32,
        pub level: usize,
        pub pd: bool,
        pub verified: bool,
        pub authentic: bool,
        pub night: bool,
        pub running: bool,
    }

    impl Policy {
        fn jeita(&mut self, t: i32, mv: i32, tick: bool) -> (i32, i32) {
            use Zone::*;
            let prev = self.zone;
            self.zone = match t {
                60.. => Hot,
                58.. if prev == Hot => Hot,
                49.. => Warm,
                47.. if prev == Warm => Warm,
                15..=17 if prev == Ten => Ten,
                15.. => Normal,
                10..=11 if matches!(prev, Five | Zero) => prev,
                10.. => Ten,
                5..=6 if matches!(prev, Zero | Cold | Minus) => prev,
                5.. => Five,
                0..=1 if matches!(prev, Cold | Minus) => prev,
                0.. => Zero,
                -8.. => Minus,
                -10.. if prev != Cold => Minus,
                _ => Cold,
            };
            if self.zone != Minus {
                self.subzero = 0;
            }
            match self.zone {
                Cold | Hot => (0, if self.zone == Hot { 4100 } else { 4200 }),
                Minus if mv <= if self.subzero == 0 { 4190 } else { 4140 } => {
                    self.subzero = 0;
                    (1_000_000, 4200)
                }
                Minus => {
                    if self.subzero == 0 {
                        self.subzero = 990_000;
                    } else if tick && mv <= 4440 {
                        self.subzero = self.subzero.saturating_sub(10_000).max(744_750);
                    }
                    (self.subzero, 4450)
                }
                Zero => (2_500_000, 4450),
                Five => (3_475_500, 4450),
                Ten => (5_958_000, 4450),
                Normal => (12_400_000, 4450),
                Warm => (2_500_000, 4100),
            }
        }
        fn aging(&mut self, mv: i32, cycles: i32, budget: i32) {
            if cycles < 0 {
                return;
            }
            let (a, delta) = if cycles > 200 {
                (4150, 200_000)
            } else {
                (4200, 100_000)
            };
            let (step, floor) = match mv {
                4391.. => (3, 5_958_000),
                4291.. => (2, 7_447_500),
                v if v > a - 10 => (1, 8_937_000),
                _ => (0, 12_400_000),
            };
            let ma = budget.min(self.vote);
            if step != 0 && ma >= floor {
                self.step = step;
                self.vote = (ma - delta).max(floor);
            }
            match self.step {
                3 if mv < 4250 => {
                    self.vote = 7_447_500;
                    self.step = 2;
                }
                2 if mv < 4150 => {
                    self.vote = 8_937_000;
                    self.step = 1;
                }
                1 if mv < a - 150 => {
                    self.vote = 12_400_000;
                    self.step = 0;
                }
                _ => {}
            }
        }
        pub fn limits(&mut self, s: Sample, now: u64) -> Limits {
            if THERMAL_98C {
                match s.soc_temp_mc {
                    Some(mc) if mc >= TRIP_MC => self.soc_hot = true,
                    Some(mc) if mc < RELEASE_MC => self.soc_hot = false,
                    _ => {}
                }
            }
            let level = thermal_level(s.level);
            let t = s.temp / 10;
            // The switch charger votes every 10 s, independently of the 100-500 ms PPS loop.
            let tick = now >= self.next_step;
            let (mut ua, mut cv) = self.jeita(t, s.mv, tick);
            if s.pd || level >= 16 {
                ua = ua.min(PD.get(level).copied().unwrap_or(0).saturating_mul(1000));
            }
            if self.vote == 0 {
                self.vote = 12_400_000;
            }
            if tick {
                self.next_step = now.saturating_add(10_000);
                self.aging(s.mv, s.cycles, ua);
            }
            let fcc = if self.soc_hot {
                0
            } else {
                self.vote.min(ua) / 1000
            };
            if s.temp <= 150 || s.temp > 480 {
                self.ffc_blocked = true;
            } else if t > 17 && t < 47 {
                self.ffc_blocked = false;
            }
            let ffc = !self.soc_hot
                && s.verified
                && s.authentic
                && s.pd
                && !s.night
                && s.soc < 95
                && self.zone == Zone::Normal
                && !self.ffc_blocked;
            if ffc {
                self.ffc_low = s.mv >= if self.ffc_low { 4446 } else { 4476 };
                cv = if self.ffc_low { 4490 } else { 4500 };
            }
            let ieoc = if !ffc {
                150
            } else if t >= 35 {
                850
            } else {
                700
            };
            let pump_cv: i32 = if ffc { 4480 } else { 4450 };
            if s.temp <= 50 || s.temp >= 480 {
                self.pps_blocked = true;
            } else if (70..=460).contains(&s.temp) {
                self.pps_blocked = false;
            }
            // The unloaded gauge can drop below the taper threshold as soon
            // as the pumps stop. Require a pack discharge before re-entry.
            if s.mv < pump_cv.saturating_sub(200) && s.soc < 90 {
                self.done = false;
                self.pump_vote = 0;
                self.taper = 0;
            }
            let dual = level < 9 && s.soc < 80 && !self.single;
            let mut pump_fcc = fcc.min(if !s.verified {
                4800
            } else if dual {
                12400
            } else {
                6000
            });
            if self.pump_vote != 0 {
                pump_fcc = pump_fcc.min(self.pump_vote);
            }
            let direct = s.pd
                && s.authentic
                && !self.pps_blocked
                && !self.done
                && level < 14
                && (if s.running {
                    s.mv >= 3100 && pump_fcc > 0
                } else {
                    s.mv >= 3500 && s.mv <= pump_cv - 30 && s.soc < 95 && pump_fcc >= 2000
                });
            Limits {
                fcc,
                cv,
                ieoc,
                ffc,
                pump_cv,
                dual,
                direct,
                pump_fcc,
            }
        }
        pub fn feedback(&mut self, l: Limits, m: Meter, scene: i32) -> bool {
            let threshold = if !THERMAL_98C && scene == 2 {
                3350
            } else {
                2500
            };
            if l.dual && m.bus <= threshold {
                self.low = self.low.saturating_add(1);
            } else {
                self.low = 0;
            }
            if l.dual
                && (self.low >= 40 || (m.mv > l.pump_cv.saturating_sub(60) && m.min_bus < 450))
            {
                self.single = true;
                self.low = 0;
            } else if self.single && m.bus > threshold + 200 {
                self.single = false;
            }
            if m.mv > l.pump_cv.saturating_sub(if m.sc { 5 } else { 10 }) {
                self.near_cv = self.near_cv.saturating_add(1);
                if self.near_cv > 6 {
                    self.pump_vote = l.pump_fcc.saturating_sub(100).max(1);
                    self.near_cv = 0;
                }
            } else {
                self.near_cv = 0;
            }
            if m.mv > l.pump_cv.saturating_sub(80) && m.bat < 2100 {
                self.taper = self.taper.saturating_add(1);
                if self.taper > 51 {
                    self.done = true;
                    self.taper = 0;
                }
            } else {
                self.taper = 0;
            }
            self.done
        }
    }

    #[test]
    fn taper_stays_done_until_pack_discharges() {
        for (verified, cv) in [(true, 4480), (false, 4450)] {
            let mut p = Policy::default();
            let s = Sample {
                mv: 4390,
                soc: 91,
                temp: 250,
                pd: true,
                authentic: true,
                verified,
                ..Default::default()
            };
            let l = p.limits(s, 0);
            assert!(l.direct);
            assert_eq!(l.pump_cv, cv);
            let m = Meter {
                mv: cv - 1,
                bat: 2099,
                ..Default::default()
            };
            for _ in 0..51 {
                assert!(!p.feedback(l, m, 0));
            }
            assert!(p.feedback(l, m, 0));
            assert!(p.done);
            assert_eq!(p.taper, 0);
            assert_ne!(p.pump_vote, 0);

            for (mv, soc) in [(4390, 91), (4271, 91), (cv - 201, 90), (cv - 200, 89)] {
                assert!(!p.limits(Sample { mv, soc, ..s }, 1300).direct);
                assert!(p.done);
                assert_ne!(p.pump_vote, 0);
            }
            let discharged = Sample {
                mv: cv - 201,
                soc: 89,
                ..s
            };
            assert!(p.limits(discharged, 2000).direct);
            assert!(!p.done);
            assert_eq!(p.pump_vote, 0);
            assert!(!p.feedback(l, m, 0));
            assert_eq!(p.taper, 1);
            p.limits(discharged, 2100);
            assert_eq!(p.taper, 0);
        }
    }

    #[derive(Default, Copy, Clone)]
    pub struct Meter {
        pub mv: i32,
        pub bus: i32,
        pub bat: i32,
        pub min_bus: i32,
        pub sc: bool,
        pub alarm: bool,
    }

    // Check each pump before summing currents. The loop regulates to CV,
    // with a separate 4600 mV stop below BAT_OVP_ALM. Allow for gauge lag.
    // VBUS may be lower than the request because of cable loss.
    pub fn pump_safe(p: Meter, die: i32, vbus: i32, requested: i32, gauge: i32) -> bool {
        (-100..3750).contains(&p.bus)
            && (-200..7000).contains(&p.bat)
            && (1..=850).contains(&die)
            && vbus > 0
            && vbus <= requested.saturating_add(250)
            && (3400..4600).contains(&p.mv)
            && gauge < 4600
            && p.mv.abs_diff(gauge) <= 350
    }

    pub fn request_ma(max: i32, fcc: i32, start: bool) -> i32 {
        let max = match max {
            3000 => 2900,
            ..=2000 => max.min(1500),
            _ => max.min(6200),
        };
        max.min(fcc / 2 + if start { 0 } else { 180 }) / 50 * 50
    }
    pub fn tune(status: u8, vbus: i32, vbat: i32) -> i32 {
        if status & 0x10 != 0 {
            -20
        } else if status & 0x20 != 0
            || (vbus > 0 && vbus < vbat.saturating_mul(2).saturating_add(250))
        {
            20
        } else {
            0
        }
    }
    pub fn voltage_step(m: Meter, l: Limits, ma: i32) -> i32 {
        let db = l.pump_fcc.saturating_sub(m.bat);
        let di = ma.saturating_sub(m.bus);
        if m.alarm || m.mv > l.pump_cv || db < -50 || di < 0 {
            return -20;
        }
        if m.mv >= l.pump_cv.saturating_sub(10) || db <= 50 || di <= 50 {
            return 0;
        }
        let step = if m.bat > 0 && m.bus > 0 && db > 1000 && di > 500 {
            100
        } else if m.bat > 0 && m.bus > 0 && db > 500 && db <= 1000 && di > 250 && di <= 500 {
            40
        } else {
            20
        };
        if !m.sc {
            return step;
        }
        // In DIV2 mode each 20 mV PPS step budgets 10 mV at the cell.
        // The meter already takes the higher of pump and gauge VBAT.
        let room = l.pump_cv.saturating_sub(m.mv).clamp(0, 50);
        let max_step = (room / 10).saturating_mul(20).max(20);
        step.min(max_step)
    }

    pub fn duty_ma(d: u8) -> i32 {
        if d < 30 {
            (i32::from(d) + 1) * 25
        } else {
            800 + (i32::from(d) - 30) * 50
        }
    }
    pub fn strobe_code(d: u8) -> u8 {
        let v = d.wrapping_mul(4);
        if v < 117 {
            v | 128
        } else {
            v - 60
        }
    }

    pub fn vdm(input: &[u8]) -> Option<(u8, [u32; 4], i32)> {
        let mut fields = crate::hw_traits::sysfs_text(input).split(|&b| b == b',');
        let cmd = match fields.next()? {
            [n @ b'1'..=b'7'] => n - b'0',
            _ => return None,
        };
        let data = fields.next().unwrap_or_default().trim_ascii();
        if fields.next().is_some() {
            return None;
        }
        if cmd <= 3 && (data == b"null" || data.is_empty()) {
            return Some((cmd, [0; 4], 0));
        }
        if data.len() > 64 || data.len() % 2 != 0 {
            return None;
        }
        fn digit(d: u8) -> Option<u8> {
            match d {
                b'0'..=b'9' => Some(d - b'0'),
                b'a'..=b'f' => Some(d - b'a' + 10),
                b'A'..=b'F' => Some(d - b'A' + 10),
                _ => None,
            }
        }
        let mut raw = [0u8; 32];
        for (dst, pair) in raw.iter_mut().zip(data.as_chunks::<2>().0) {
            let [a, b] = pair;
            *dst = digit(*a)? << 4 | digit(*b)?;
        }
        let mut words = [0; 4];
        let count = match cmd {
            1..=3 => 0,
            4 | 5 if data.len() >= 32 => {
                for (w, bytes) in words.iter_mut().zip(raw.as_chunks::<4>().0) {
                    *w = u32::from_be_bytes(*bytes);
                }
                4
            }
            6 | 7 if !data.is_empty() => {
                words[0] = u32::from_le_bytes([raw[0], raw[1], raw[2], raw[3]]);
                1
            }
            _ => return None,
        };
        Some((cmd, words, count))
    }
}
use policy::{Limits, Meter, Sample};
#[derive(Default, Clone, Copy)]
pub struct Battery {
    pub authenticated: bool,
    pub voltage_mv: i32,
    pub current_ma: i32,
    pub temperature_decic: i32,
    pub capacity: i32,
    pub cycle_count: i32,
}
#[derive(Default, Clone, Copy)]
pub struct Pump {
    pub master: bool,
    pub enabled: bool,
    pub present: bool,
    pub part: u8,
    pub vbus_mv: i32,
    pub vbat_mv: i32,
    pub ibus_ma: i32,
    pub ibat_ma: i32,
    pub tdie_deci_c: i32,
    pub alarm: u8,
    pub fault: u8,
    pub status: u8,
    pub watchdog: u8,
}
impl Pump {
    // Check each idle converter against the actual pack and settled
    // contract before either charge-enable write. The slave's hardware
    // in-range detector is not used on this dual-standalone board.
    fn ready_to_start(&self, request_mv: i32, gauge_mv: i32) -> bool {
        let meter = Meter {
            bus: self.ibus_ma,
            bat: self.ibat_ma,
            mv: self.vbat_mv,
            ..Default::default()
        };
        !self.enabled
            && self.fault == 0
            && self.alarm & 0xf0 == 0
            && self.status == 0
            && self.watchdog & 8 == 0
            && self.vbus_mv.abs_diff(request_mv) <= 250
            && (0..=950).contains(&(i64::from(self.vbus_mv) - 2 * i64::from(self.vbat_mv)))
            && self.ibus_ma <= 100
            && self.ibat_ma <= 200
            && policy::pump_safe(meter, self.tdie_deci_c, self.vbus_mv, request_mv, gauge_mv)
    }
}
#[derive(Default, Clone, Copy)]
pub struct Info {
    pub attached: bool,
    pub is_sink: bool,
    pub pd_ready: bool,
    pub uvdm_connected: bool,
    pub partner_vid: u16,
    pub partner_pid: u16,
    pub session_seq: u32,
    pub nr_source_caps: u8,
    pub source_caps: [u32; 7],
}

pub trait Telemetry {
    fn now(&self) -> u64;
    fn session(&self) -> u32;
    fn pump_sample(&self, master: bool) -> Io<Pump>;
    fn snapshot(&self, master: bool) -> Io<Pump> {
        let p = self.pump_sample(master)?;
        if !p.present || p.master != master || p.fault != 0 || p.status & 0x40 != 0 {
            return Err(EIO);
        }
        Ok(p)
    }
}
/// Operations serialized by the PMU hardware lock. No blocking PD commands here.
pub trait Backend: I2cBus + Delay + Telemetry + Default {
    /// Return success for an enable only after the startup delay and readback.
    fn pump_enable(&self, master: bool, on: bool) -> i32;
    fn set_charging(&self, on: bool) -> i32;
    fn set_fast(&self, on: bool) -> i32;
    fn request_poll(&self);
    fn arm_timeout(&self, ms: u32);
    fn sync_brightness(&self, values: [u32; 5]);
}

#[derive(Copy, Clone, PartialEq, Eq, Debug)]
pub enum Property {
    Online,
    Current,
    Voltage,
}
pub trait Source {
    fn contract(&self) -> Io<Contract>;
    fn online(&self) -> Io<i32>;
    fn set(&self, prop: Property, value: i32) -> Io;
}
/// Long-running transactions release hardware access before re-entering PD.
/// A source handle owns the supply reference for the duration of one tick.
pub trait Runtime: Telemetry {
    type Bus: Backend;
    type Supply: Source;
    fn hw<T>(&self, f: impl FnOnce(&mut Hardware<Self::Bus>) -> T) -> T;
    fn source(&self) -> Io<Self::Supply>;
    fn battery(&self, pps: bool) -> Io<Battery>;
    fn soc_temp_mc(&self) -> Option<i32> {
        None
    }
    /// Virtual sensors with fallback values must confirm cooldown on the die.
    fn confirm_soc_cool(&self) -> Option<i32> {
        None
    }
    fn scene(&self) -> i32;
    fn info(&self) -> Info;
    fn identity(&self) -> Io<(u16, u16)>;
    fn revoke(&self, seq: u32);
    fn refresh(&self, seq: u32, mi: bool) -> Io;
    fn vendor(&self, seq: u32, header: u32, words: &[u32], resp: &mut [u32; 7]) -> Io<usize>;
}

#[derive(Default)]
pub struct Engine<R> {
    pub runtime: R,
    pub seq: u32,
    pub auth: Auth,
    policy: policy::Policy,
    ramp: Ramp,
    retry: u64,
    // A rejected pump configuration is not a reason to toggle VBUS
    // continuously. Only a new connection may attempt direct charge again.
    pps_fault: bool,
}
#[derive(Default, Copy, Clone, PartialEq)]
pub struct Report {
    pub present: bool,
    pub kind: i32,
    pub mv: i32,
    pub ma: i32,
}
impl Report {
    // Stock exposes PD on the USB supply itself. Android classifies
    // USB_PD as AC power. Extcon follows attachment independently.
    pub fn mains(self) -> bool {
        matches!(self.kind, 2 | 5)
    }
    pub fn pd_active(self) -> i32 {
        match self.kind {
            6 => 1,
            8 => 2,
            _ => 0,
        }
    }
    pub fn online(self, mains: bool, suspended: bool) -> bool {
        self.present && !suspended && mains == self.mains()
    }
    pub fn new(c: Contract, port: u8) -> Self {
        if matches!(c.kind, 6 | 8) && c.online != 0 {
            return Self {
                present: true,
                kind: if c.online == 2 { 8 } else { 6 },
                mv: c.mv,
                ma: c.ma,
            };
        }
        let (kind, ma) = match port {
            // MT6360 SDP and CDP are data hosts. SDPNSTD (3) is
            // ambiguous, so prefer a live elevated CC advertisement.
            2 => (1, 500),
            5 => (3, 1500),
            _ if c.online == 1 && c.kind == 5 && matches!(c.ma, 1500 | 3000) => (5, c.ma),
            3 => (1, 1000),
            4 | 6 => (2, 2000),
            _ => (0, 500),
        };
        Self {
            present: true,
            kind,
            mv: 5000,
            ma,
        }
    }
}

#[derive(Default, Clone, Copy)]
pub struct Contract {
    pub online: i32,
    pub kind: i32,
    pub mv: i32,
    pub ma: i32,
    pub lo: i32,
    pub hi: i32,
    pub max: i32,
}
#[derive(Default)]
pub struct Hardware<B> {
    pub bus: B,
    pub initialized: bool,
    pub live: bool,
    pub registered: bool,
    pub closing: bool,
    pub generation: usize,
    pub sink: bool,
    pub source: bool,
    pub suspend: bool,
    pub level: usize,
    pub night: bool,
    pub flash: Flash,
    pub report: Report,
    pub ffc: bool,
    pub charging: bool,
    active: u8,
    buck: bool,
    pending: bool,
    xm: bool,
    hv: bool,
    requested: bool,
    qc_after: u64,
    qc_type: u8,
}
const CTRL1: u8 = 0x11;
const CTRL2: u8 = 0x12;
const DEVICE_TYPE: u8 = 0x22;
const FOD: u8 = 0xe7;

impl<B: Backend> Hardware<B> {
    pub fn bind_xm(&mut self) -> Io {
        if self.xm {
            return Err(EBUSY);
        }
        self.bus
            .write_read(XM, &[0x14], &mut [0])
            .map_err(|e| e.to_errno())?;
        self.xm = true;
        Ok(())
    }
    pub fn unbind_xm(&mut self) {
        if self.hv && self.initialized {
            let _ = self.stop();
        }
        let _ = self.hv_off();
        self.xm = false;
        self.hv = false;
        self.requested = false;
        self.qc_type = 0;
        if self.live {
            self.bus.request_poll();
        }
    }
    fn xm_word(&mut self, reg: u8) -> Io<u16> {
        let mut bytes = [0; 2];
        self.bus
            .write_read(XM, &[reg], &mut bytes)
            .map_err(|e| e.to_errno())?;
        Ok(u16::from_le_bytes(bytes))
    }
    fn xm_write(&mut self, reg: u8, value: u8) -> Io {
        self.bus.write(XM, &[reg, value]).map_err(|e| e.to_errno())
    }
    fn hv_off(&mut self) -> Io {
        if self.hv {
            self.xm_write(5, 0)?;
            self.hv = false;
        }
        self.requested = false;
        self.qc_type = 0;
        Ok(())
    }
    // Legacy chopin_hvdcp: use QC2 compatibility mode on DCP only. Never
    // report 9 V until XMUSB350 VIN and the independent pump ADC agree.
    fn qc(&mut self, c: Contract, temp: i32) -> Io {
        if !self.xm
            || c.kind != 5
            || c.online != 1
            || self.report.kind != 2
            || self.flash.camera
            || self.bus.now() < self.qc_after
            || !(100..=440).contains(&temp)
        {
            return self.hv_off();
        }
        let status = self.xm_word(0x11)?;
        let kind = (status & 31) as u8;
        if !matches!(status >> 8, 0 | 4) {
            return Err(EIO);
        }
        if !self.hv {
            if matches!(kind, 5..=11 | 16) && self.bus.snapshot(true).is_ok() {
                self.hv = true;
                self.xm_write(5, 1)?;
            }
            return Ok(());
        }
        if !matches!(kind, 6..=11) {
            return Ok(());
        }
        let raw = self.xm_word(0x12)?;
        let vin = i32::from(raw.swap_bytes());
        if vin > 1023 {
            return Err(EIO);
        }
        let mv = self.bus.snapshot(true)?.vbus_mv;
        if mv.abs_diff(vin * 2400 * 502 / (1024 * 62)) > 500 {
            return Err(EIO);
        }
        match mv {
            8500..=9500 => {
                self.report.mv = 9000;
                self.qc_type = kind;
            }
            4500..=5500 if !self.requested => {
                self.xm_write(2, 2)?;
                self.requested = true;
            }
            4500..=9500 => {}
            _ => return Err(EIO),
        }
        Ok(())
    }
    // Stock mt6360_pmu_i2c.c uses unframed register data at 0x34.
    // The CRC8+length protocol in mt6360_pmic_i2c.c is a different slave.
    fn read(&mut self, reg: u8) -> Io<u8> {
        let mut value = [0];
        self.bus
            .write_read(PMU, &[reg], &mut value)
            .map_err(|e| e.to_errno())?;
        Ok(value[0])
    }
    fn update(&mut self, reg: u8, mask: u8, bits: u8) -> Io {
        let old = self.read(reg)?;
        let value = (old & !mask) | (bits & mask);
        if value == old {
            return Ok(());
        }
        self.bus
            .write(PMU, &[reg, value])
            .map_err(|e| e.to_errno())?;
        if (self.read(reg)? ^ value) & mask != 0 {
            return Err(EIO);
        }
        Ok(())
    }
    pub fn init(&mut self) -> Io {
        let generation = self.generation.wrapping_add(1);
        *self = Self {
            generation,
            xm: self.xm,
            bus: core::mem::take(&mut self.bus),
            ..Self::default()
        };
        if self.read(0)? & 0xf0 != 0x50 {
            return Err(ENODEV);
        }
        self.initialized = true;
        self.pending = true;
        self.off()?;
        self.update(0x61, 0x60, 0x60)?; // VIN OVP 14.5 V
        self.update(0x2c, 0x3f, 0)?; // K10A disables IR compensation
        self.update(0x19, 8, 8)?; // EOC_EN
        self.update(0x15, 0xfc, 23 << 2)?; // 4425 + 23 * 25 mV
        self.update(0x1a, 7, 4)?; // 1.8 A OC for the 1.5 A source PDO
        self.update(0x7e, 15, 0)?;
        self.update(0x73, 127, 11)?; // first 64 + n*32 ms >= 400
        self.program(500, 2000, 4450, 4400, 150)?;
        self.update(CTRL2, 0x1f, 0x1a) // termination, AICR source, CFO, charger off
    }
    fn program(&mut self, input: i32, charge: i32, cv: i32, mivr: i32, ieoc: i32) -> Io {
        let code = |v: i32, base: i32, step: i32, max: i32| {
            (v.saturating_sub(base) / step).clamp(0, max) as u8
        };
        self.update(0x13, 0xfd, code(input, 100, 50, 63) << 2)?;
        self.update(0x16, 0xfe, code(mivr, 3900, 100, 95) << 1)?;
        self.update(0x14, 0xfe, code(cv, 3900, 10, 81) << 1)?;
        self.update(0x19, 0xf0, code(ieoc, 100, 50, 15) << 4)?;
        self.update(0x17, 0xfc, code(charge, 100, 100, 49) << 2)
    }
    fn buck_off(&mut self) -> Io {
        // MT6360 VSYS workaround: ramp ICHG to 500 mA before clearing CHG_EN.
        if self.read(CTRL2).unwrap_or(1) & 1 != 0 {
            if let Ok(code) = self.read(0x17).map(|r| r >> 2) {
                if code > 4 && self.update(0x17, 0xfc, 4 << 2).is_ok() {
                    self.bus.delay_us(u32::from(code - 4) * 4000);
                }
            }
        }
        let rc = self.update(CTRL2, 1, 0);
        if rc.is_ok() {
            self.buck = false;
        }
        rc.and(self.update(0x1d, 128, 0))
    }
    fn pump(&mut self, master: bool, on: bool) -> Io {
        let bit = if master { 2 } else { 1 };
        let was_active = self.active & bit != 0;
        if on {
            self.active |= bit;
        }
        let rc = self.bus.pump_enable(master, on);
        if rc == ENODEV && !was_active {
            self.active &= !bit;
            if !on {
                return Ok(());
            }
        }
        check(rc)?;
        if !on {
            self.active &= !bit;
        }
        Ok(())
    }
    fn pumps_off(&mut self) -> Io {
        // K10A mi,cp-master-disable-fisrt: the slave is the primary pump.
        self.pump(true, false).and(self.pump(false, false))
    }
    fn charging(&mut self, on: bool) {
        if self.charging != on && self.bus.set_charging(on) == 0 {
            self.charging = on;
        }
    }
    fn fast(&mut self, on: bool) -> Io {
        if self.ffc != on {
            let rc = self.bus.set_fast(on);
            if on || rc != ENODEV {
                check(rc)?;
            }
            self.ffc = on;
        }
        Ok(())
    }
    pub fn stop(&mut self) -> Io {
        let result = self
            .pumps_off()
            .and(self.buck_off())
            .and(self.hv_off())
            .and(self.update(CTRL1, 4, if self.suspend && !self.source { 4 } else { 0 }));
        self.pending = result.is_err();
        self.charging(false);
        result
    }
    pub fn off(&mut self) -> Io {
        self.sink = false;
        let mut boost = Err(EIO);
        for _ in 0..3 {
            boost = self.update(CTRL1, 1, 0);
            if boost.is_ok() {
                self.source = false;
                break;
            }
            self.bus.delay_us(1000);
        }
        let rc = boost
            .and(self.stop())
            .and(self.update(DEVICE_TYPE, 128, 0))
            .and(self.fast(false));
        self.pending = rc.is_err();
        self.report = Default::default();
        rc
    }
    pub fn role(&mut self, source: bool, sink: bool) -> Io {
        if !self.initialized {
            return Err(ENODEV);
        }
        if source && self.source && !sink && !self.closing && self.read(CTRL1)? & 1 != 0 {
            return Ok(());
        }
        self.off()?;
        if !source && !sink {
            return Ok(());
        }
        if self.closing || source && sink {
            return Err(EBUSY);
        }
        if sink {
            self.qc_after = self.bus.now().saturating_add(20_000);
            self.update(DEVICE_TYPE, 128, 128)?;
            self.sink = true;
        } else {
            // chopin_pd has just checked vSafe0V, CC polarity and Rd.
            self.update(CTRL1, 4, 0)?;
            self.update(0x15, 0xfc, 23 << 2)?;
            self.update(0x1a, 7, 4)?;
            if self.read(FOD)? & 16 != 0 {
                return Err(EBUSY);
            }
            if let Err(e) = self.update(CTRL1, 1, 1) {
                let _ = self.off();
                return Err(e);
            }
            self.source = true;
        }
        Ok(())
    }
    fn valid(&self, seq: u32) -> Io {
        if !self.live || self.source || !self.sink || self.bus.session() != seq {
            return Err(ESTALE);
        }
        if self.pending || self.suspend || thermal_level(self.level) >= 16 {
            return Err(EBUSY);
        }
        Ok(())
    }
    fn buck(&mut self, c: Contract, l: Limits, g: &Battery) -> Io {
        if self.active != 0 {
            self.pumps_off()?;
        }
        let level = thermal_level(self.level);
        let (input, mut charge) = match self.report.kind {
            6 => (c.ma.min(3000), 3000),
            2 if self.report.mv >= 9000 => policy::qc_limits(self.qc_type, level),
            2 => (policy::DCP.get(level).copied().unwrap_or(0).min(1500), 2000),
            5 if self.report.ma == 3000 => (3000, 3000),
            5 => (1500, 2000),
            _ => (self.report.ma, self.report.ma),
        };
        if !g.authenticated {
            charge = charge.min(2000);
        }
        if input < 100 || l.fcc < 100 {
            return self.stop();
        }
        self.program(
            input,
            charge.min(l.fcc),
            l.cv,
            4400.max(self.report.mv.saturating_sub(800)),
            l.ieoc,
        )?;
        self.update(CTRL1, 5, 0)?;
        self.update(0x1d, 128, 128)?;
        self.update(CTRL2, 0x1f, 0x1b)?;
        self.buck = true;
        self.charging(true);
        Ok(())
    }
    fn measure(&self, dual: bool, requested: i32, gauge: i32) -> Io<Meter> {
        let mut m = Meter {
            min_bus: i32::MAX,
            ..Default::default()
        };
        for master in [false, true] {
            if master && !dual {
                break;
            }
            let p = self.bus.snapshot(master)?;
            let sample = Meter {
                bus: p.ibus_ma,
                bat: p.ibat_ma,
                mv: p.vbat_mv,
                ..Default::default()
            };
            if !p.enabled
                || p.alarm & 0x80 != 0
                || (p.part == 0x51 && (p.status & 4 == 0 || p.watchdog & 0x8f != 2))
                || p.watchdog & 8 != 0
                || !policy::pump_safe(sample, p.tdie_deci_c, p.vbus_mv, requested, gauge)
            {
                return Err(EIO);
            }
            m.sc |= matches!(p.part, 0 | 0x51);
            m.bus = m.bus.saturating_add(p.ibus_ma);
            m.min_bus = m.min_bus.min(p.ibus_ma);
            m.bat = m.bat.saturating_add(p.ibat_ma);
            m.mv = m.mv.max(p.vbat_mv);
            // BUS_OVP / BUS_OCP and VBUS_ERRORHI. BAT_OCP_ALM at 6 A per
            // pump is not the 7 A hardware trip; the FCC loop controls IBAT.
            m.alarm |= p.alarm & 0x30 != 0
                || p.status & 0x10 != 0
                || p.ibus_ma >= 3500
                || (p.part == 0x51 && p.alarm & 0x40 != 0);
        }
        Ok(m)
    }
}
/// Stock flashlight_core attributes. The ioctl uses one-based IDs, whereas
/// these records use type 0, color temperature 0 or 1, and part 0.
pub const FLASH_ATTRS: [(&core::ffi::CStr, u16); 7] = [
    (c"flashlight_capability", 0o444),
    (c"flashlight_charger", 0o664),
    (c"flashlight_current", 0o664),
    (c"flashlight_fault", 0o444),
    (c"flashlight_pt", 0o664),
    (c"flashlight_strobe", 0o664),
    (c"flashlight_sw_disable", 0o664),
];

fn channel(kind: i32, ct: i32, part: i32) -> Io<usize> {
    match (kind, ct, part) {
        (0, 0, 0) => Ok(0),
        (0, 1, 0) => Ok(1),
        _ => Err(EINVAL),
    }
}

fn record<const N: usize>(input: &[u8]) -> Io<[i32; N]> {
    crate::hw_traits::sysfs_numbers(crate::hw_traits::sysfs_text(input)).map_err(|_| EINVAL)
}

impl Flash {
    /// torch_0/1 in mA (bounded by the LED class), switch_0/1 and chopin:torch.
    /// Staged currents alone must never make an inactive channel appear lit.
    pub fn brightness_values(&self) -> [u32; 5] {
        let value = |bit, duty| {
            if self.mask & bit == 0 {
                0
            } else {
                policy::duty_ma(duty).min(255) as u32
            }
        };
        let a = value(2, self.levels[0]);
        let b = value(1, self.levels[1]);
        [a, b, u32::from(a != 0), u32::from(b != 0), a.max(b)]
    }
}

impl<B: Backend> Hardware<B> {
    pub fn flash_fault(&mut self) -> Io<u8> {
        Ok(self.read(0xe9)? & 0xc8)
    }

    // Stock mt6360_fled_is_ready checks CHG_STAT2.FLED_CHG_VINOVP.
    pub fn flash_ready(&mut self) -> Io<[i32; 2]> {
        let healthy = self.read(0xe1)? & 8 == 0 && self.flash_fault()? == 0;
        Ok(self.flash.charger.map(|v| i32::from(healthy && v)))
    }

    pub fn flash_store(&mut self, name: &[u8], input: &[u8]) -> Io {
        if !self.live {
            return Err(ENODEV);
        }
        match name {
            b"flashlight_current" => {
                let [kind, ct, part] = record(input)?;
                self.flash.selected = channel(kind, ct, part)? as i32;
            }
            b"flashlight_charger" => {
                let [kind, ct, part, status] = record(input)?;
                let ch = channel(kind, ct, part)?;
                if !matches!(status, 0 | 1) {
                    return Err(EINVAL);
                }
                *self.flash.charger.get_mut(ch).ok_or(EINVAL)? = status == 1;
            }
            b"flashlight_pt" => {
                let pt = record(input)?;
                if !matches!(pt, [0..=2, 0..=1, 0..=1, 0..=1]) {
                    return Err(EINVAL);
                }
                self.flash.pt = pt;
            }
            b"flashlight_sw_disable" => {
                let [0, status @ 0..=1] = record(input)? else {
                    return Err(EINVAL);
                };
                self.flash.sw_disabled = status != 0;
                if self.flash.sw_disabled {
                    self.dark()?;
                }
            }
            b"flashlight_strobe" => {
                let [kind, ct, part, level, duration] = record(input)?;
                let ch = channel(kind, ct, part)?;
                if !(-1..=34).contains(&level) || !(0..=3000).contains(&duration) {
                    return Err(EINVAL);
                }
                if level < 0 || duration == 0 {
                    return self.dark();
                }
                // Use the existing deadline worker. Sleeping here would hold
                // the PMU lock across the pulse and block emergency dark().
                self.light(
                    2 >> (ch & 1),
                    [level as u8; 2],
                    level >= 12,
                    duration as u32,
                )?;
            }
            _ => return Err(EINVAL),
        }
        Ok(())
    }

    fn publish_light(&self) {
        self.bus.sync_brightness(self.flash.brightness_values());
    }
}

pub struct Flash {
    pub selected: i32,
    pub sw_disabled: bool,
    pub pt: [i32; 4],
    charger: [bool; 2],
    levels: [u8; 2],
    pub camera: bool,
    users: u32,
    drivers: u32,
    duty: u8,
    timeout: u32,
    deadline: u64,
    torch: [u8; 2],
    mask: u8,
    strobe: bool,
}
impl Default for Flash {
    fn default() -> Self {
        Self {
            selected: 0,
            sw_disabled: false,
            pt: [0, 0, 0, 1],
            charger: [true; 2],
            levels: [0; 2],
            camera: false,
            users: 0,
            drivers: 0,
            duty: 0,
            timeout: 600,
            deadline: 0,
            torch: [0; 2],
            mask: 0,
            strobe: false,
        }
    }
}
impl<B: Backend> Hardware<B> {
    pub fn dark(&mut self) -> Io {
        self.flash.deadline = 0;
        let rc = self.update(0x7e, 15, 0);
        if rc.is_ok() {
            self.flash.mask = 0;
            self.flash.strobe = false;
            self.publish_light();
        } else if self.live {
            self.flash.deadline = self.bus.now().saturating_add(10);
            self.bus.arm_timeout(10);
        }
        rc
    }
    fn light(&mut self, mask: u8, levels: [u8; 2], strobe: bool, ms: u32) -> Io {
        if mask != 0 && self.flash.sw_disabled {
            self.publish_light();
            return Err(EBUSY);
        }
        self.dark()?;
        if mask == 0 {
            return Ok(());
        }
        self.bus.delay_us(if strobe { 400 } else { 500 });
        for (d, reg, bit) in [(levels[0], 0x74, 2), (levels[1], 0x78, 1)] {
            if mask & bit == 0 {
                continue;
            }
            if strobe {
                self.update(reg, 255, policy::strobe_code(d))?;
            } else {
                self.update(reg + 1, 31, d.min(11) * 2)?;
            }
        }
        if let Err(e) = self.update(0x7e, 15, mask | if strobe { 4 } else { 8 }) {
            let _ = self.dark();
            return Err(e);
        }
        self.flash.mask = mask;
        self.flash.strobe = strobe;
        self.flash.levels = levels;
        self.publish_light();
        // Hardware cuts off flash mode even when userspace disables its timer.
        let ms = if strobe && (ms == 0 || ms > 400) {
            400
        } else {
            ms
        };
        if ms != 0 {
            self.flash.deadline = self.bus.now().saturating_add(u64::from(ms));
            self.bus.arm_timeout(ms);
        }
        Ok(())
    }
}

impl<B: Backend> Hardware<B> {
    pub fn limit(&mut self, value: usize) -> Io {
        if value > 16 {
            return Err(EINVAL);
        }
        if !self.live {
            return Err(ENODEV);
        }
        self.level = thermal_level(value);
        self.bus.request_poll();
        if self.level == 16 && self.sink {
            self.stop()?;
        }
        Ok(())
    }
    pub fn timeout(&mut self) {
        if !self.live || self.flash.deadline == 0 {
            return;
        }
        let left = self.flash.deadline.saturating_sub(self.bus.now());
        if left > 0 {
            self.bus.arm_timeout(left as u32);
        } else {
            let _ = self.dark();
        }
    }
    pub fn brightness(&mut self, idx: usize, value: u8) -> Io {
        let ch = idx & 1;
        let bit = 2 >> ch;
        match idx {
            0 | 1 => {
                self.flash.torch[ch] = value / 25;
                Ok(())
            }
            2 | 3 => {
                let [a, b] = self.flash.torch;
                let mask = if self.flash.strobe {
                    0
                } else {
                    self.flash.mask
                } & !bit;
                let mask = if value > 0 && self.flash.torch[ch] > 0 {
                    mask | bit
                } else {
                    mask
                };
                self.light(mask, [a.saturating_sub(1), b.saturating_sub(1)], false, 0)
            }
            _ if value == 0 => self.dark(),
            4 | 5 => self.light(bit, [value.min(3); 2], false, 0),
            6 => self.light(3, [value.min(12); 2], value >= 12, 0),
            7 => self.light(3, [(value / 25).saturating_sub(1); 2], false, 0),
            8 | 9 => self.light(bit, [value.min(34); 2], true, 50),
            _ => Err(EINVAL),
        }
    }
    pub fn open(&mut self) {
        self.flash.users = self.flash.users.saturating_add(1)
    }
    pub fn release(&mut self) -> Io {
        self.flash.users = self.flash.users.saturating_sub(1);
        if self.flash.users == 0 {
            self.flash.drivers = 0;
            self.flash.camera = false;
            self.bus.request_poll();
            return self.dark();
        }
        Ok(())
    }
    pub fn ioctl(&mut self, nr: u8, v: i32) -> Io<Option<i32>> {
        let duty = v.clamp(0, 34) as u8;
        match nr {
            30 => {
                if v != 0 {
                    self.flash.drivers = self.flash.drivers.saturating_add(1);
                } else {
                    self.flash.drivers = self.flash.drivers.saturating_sub(1);
                    if self.flash.drivers == 0 {
                        self.flash.camera = false;
                        self.bus.request_poll();
                        self.dark()?;
                    }
                }
            }
            100 => self.flash.timeout = v as u32,
            110 => {
                // Stock SET_DUTY updates both current selectors immediately,
                // including when the camera adjusts a lit torch.
                for reg in [0x74, 0x78] {
                    if duty < 12 {
                        self.update(reg + 1, 31, duty * 2)?;
                    }
                    self.update(reg, 255, policy::strobe_code(duty))?;
                }
                self.flash.duty = duty;
                if duty < 12 || self.flash.strobe {
                    self.flash.levels = [duty; 2];
                }
                self.publish_light();
            }
            115 => {
                let d = self.flash.duty;
                self.light(
                    if v != 0 { 3 } else { 0 },
                    [d; 2],
                    d >= 12,
                    self.flash.timeout,
                )?;
            }
            120 => self.dark()?,
            215 => {
                self.flash.camera = v & 1 != 0;
                self.bus.request_poll();
            }
            105 | 125 | 175 | 180 | 190 => {}
            _ => {
                return Ok(Some(match nr {
                    130 | 131 | 170 | 182 | 185 => 0,
                    155 | 160 | 165 | 166 | 210 | 220 => 1,
                    195 => i32::from(self.sink),
                    200 => i32::from(self.source),
                    225 => 35,
                    230 => 11,
                    235 => policy::duty_ma(duty),
                    240 => 400,
                    250 | 251 => i32::from(self.flash_fault()?),
                    _ => return Err(-25),
                }))
            }
        }
        Ok(None)
    }
}
const MI: u16 = 0x2717;
#[derive(Default)]
pub struct Auth {
    pub vid: u16,
    pub pid: u16,
    pub verifying: bool,
    pub verified: bool,
    pub refresh: bool,
    pub revoking: bool,
    pub attempts: u8,
    read: bool,
    cmd: u8,
    reply: [u32; 4],
}
impl<R: Runtime> Engine<R> {
    /// Run under the caller's transaction lock. A new cable loses all
    /// previous authentication, battery hysteresis and PPS ramp state.
    /// Reconnecting a cable cannot establish that the SoC has cooled.
    pub fn transaction<T>(&mut self, f: impl FnOnce(&mut Self) -> Io<T>) -> Io<T> {
        let seq = self.runtime.session();
        if self.seq != seq {
            self.seq = seq;
            self.auth = Auth::default();
            let soc_hot = self.policy.soc_hot;
            self.policy = policy::Policy::default();
            self.policy.soc_hot = soc_hot;
            self.ramp = Ramp::default();
            self.retry = 0;
            self.pps_fault = false;
        }
        let result = f(self);
        if self.runtime.session() != seq {
            Err(ESTALE)
        } else {
            result
        }
    }
    pub fn verifying(&mut self, on: bool) -> Io {
        self.auth.verifying = on;
        if on {
            self.pause()?
        }
        Ok(())
    }
    pub fn input_suspend(&mut self, on: bool) -> Io {
        self.runtime.hw(|h| h.suspend = on);
        if on {
            self.pause()?
        }
        Ok(())
    }
    pub fn identify(&mut self, i: Info) -> Io {
        if self.auth.vid != 0 || !i.attached || !i.is_sink {
            return Ok(());
        }
        if i.partner_vid != 0 {
            self.auth.vid = i.partner_vid;
            self.auth.pid = i.partner_pid;
        } else if i.pd_ready {
            if let Ok((vid, pid)) = self.runtime.identity() {
                self.auth.vid = vid;
                self.auth.pid = pid;
            }
        }
        if self.seq != self.runtime.session() {
            return Err(ESTALE);
        }
        Ok(())
    }
    pub fn revoke(&mut self) -> Io {
        self.auth.verified = false;
        self.auth.read = false;
        self.auth.refresh = false;
        self.auth.attempts = 0;
        if self.auth.cmd == 5 {
            self.auth.cmd = 0;
            self.auth.reply = [0; 4];
        }
        // Revoke can immediately change the RDO. Retry from poll if the
        // physical disable or return to the fixed contract failed.
        self.auth.revoking = true;
        self.pause()?;
        self.runtime.revoke(self.seq);
        self.auth.revoking = false;
        Ok(())
    }
    pub fn command(&mut self, bytes: &[u8]) -> Io {
        self.auth.cmd = 9; // NAN_ACK until a matching reply arrives
        self.auth.reply = [0; 4];
        let Some((cmd, words, count)) = policy::vdm(bytes) else {
            self.auth.read = false;
            return Err(EINVAL);
        };
        let i = self.runtime.info();
        self.identify(i)?;
        if self.auth.vid != 0 && self.auth.vid != MI {
            return Err(ENODEV);
        }
        if matches!(cmd, 4 | 5) {
            self.revoke()?;
        }
        let header = (u32::from(MI) << 16) | 0x100 | u32::from(cmd);
        let mut resp = [0u32; 7];
        let result = self.runtime.vendor(
            self.seq,
            header,
            words.get(..count as usize).ok_or(EINVAL)?,
            &mut resp,
        );
        if self.runtime.session() != self.seq {
            return Err(ESTALE);
        }
        let min = match cmd {
            5 => 5,
            1..=3 => 2,
            _ => 1,
        };
        if matches!(result,Ok(n) if n>=min && n<=7)
            && resp[0] >> 16 == u32::from(MI)
            && resp[0] as u8 == cmd
        {
            self.auth.vid = MI;
            self.auth.cmd = cmd;
            self.auth.reply = [resp[1], resp[2], resp[3], resp[4]];
        }
        Ok(())
    }
    pub fn verdict(&mut self, bytes: &[u8]) -> Io {
        if bytes != b"1" {
            self.revoke()?;
            return if bytes == b"0" { Ok(()) } else { Err(EINVAL) };
        }
        let i = self.runtime.info();
        if !self.auth.read || !i.is_sink || !i.attached || self.seq != i.session_seq {
            self.revoke()?;
            return Err(ESTALE);
        }
        if !self.auth.verified {
            self.auth.refresh = true;
            self.auth.attempts = 3;
            self.auth.verified = true;
        }
        Ok(())
    }
}
impl Auth {
    pub fn response(&mut self, connected: bool) -> (u8, [u32; 4]) {
        if self.cmd == 0 && connected {
            self.cmd = 8
        }
        if self.cmd == 5 {
            self.read = true
        }
        (self.cmd, self.reply)
    }
}
impl Report {
    pub fn quick_charge(self, available: bool, verified: bool, w: u32) -> i32 {
        let pd = matches!(self.kind, 6 | 8);
        if !available {
            0
        } else if pd && verified {
            if w >= 50 {
                4
            } else {
                3
            }
        } else {
            i32::from(pd || self.mv >= 9000)
        }
    }
}
pub fn tier(w: u32) -> u32 {
    match w {
        65 => 65,
        60.. => 67,
        55.. => 55,
        50.. => 50,
        _ => w,
    }
}
pub fn watts(i: Info) -> u32 {
    if !i.attached || !i.is_sink || !i.pd_ready {
        return 0;
    }
    i.source_caps
        .iter()
        .take(usize::from(i.nr_source_caps))
        .filter(|&&v| v >> 28 == 12)
        .map(|&v| ((v >> 17) & 255) * (v & 127) / 200)
        .max()
        .unwrap_or(0)
}

#[derive(Default, Clone, Copy)]
pub struct Ramp {
    // Set before asking the provider to switch. A controller may have
    // accepted that request even if the first contract read then fails.
    requested: bool,
    mv: i32,
    ma: i32,
    running: bool,
    dual: bool,
    tunes: u8,
}

impl<R: Runtime> Engine<R> {
    fn write(&self, src: &R::Supply, seq: u32, prop: Property, value: i32) -> Io {
        if prop != Property::Online || value == 2 {
            self.runtime.hw(|h| {
                h.valid(seq)?;
                if h.buck || h.flash.camera {
                    Err(EBUSY)
                } else {
                    Ok(())
                }
            })?;
        }
        if self.runtime.session() != seq {
            return Err(ESTALE);
        }
        src.set(prop, value)?;
        if self.runtime.session() != seq {
            return Err(ESTALE);
        }
        Ok(())
    }
    fn fixed(&self, src: &R::Supply, seq: u32) -> Io {
        if src.online()? == 2 {
            self.write(src, seq, Property::Online, 1)?;
        }
        Ok(())
    }
    pub fn pause(&mut self) -> Io {
        self.ramp = Ramp::default();
        self.runtime.hw(|h| h.stop())?;
        self.fixed(&self.runtime.source()?, self.seq)
    }
    /// Distinguish idle, voltage tuning and active pump operation.
    pub fn pps_state(&self) -> (bool, bool, bool) {
        (self.ramp.mv != 0, self.ramp.running, self.ramp.dual)
    }

    pub fn tick(&mut self) -> Io<u32> {
        if !self.runtime.hw(|h| h.sink) {
            self.ramp = Ramp::default();
            return self.runtime.hw(|h| {
                if h.pending {
                    h.off()?;
                }
                if h.source && h.read(CTRL1)? & 1 == 0 {
                    h.off()?;
                }
                Ok(if h.source { 500 } else { 3000 })
            });
        }
        let src = self.runtime.source();
        let result = match &src {
            Ok(s) => self.apply(s),
            Err(e) => Err(*e),
        };
        if result.is_err() {
            let had_pps = self.ramp.requested;
            // Include errors obtaining a fresh gauge or source snapshot,
            // which occur before pps() and used to bypass the fault latch.
            if had_pps && !matches!(result, Err(EBUSY | ESTALE)) {
                self.pps_fault = true;
            }
            self.ramp = Ramp::default();
            if had_pps || matches!(result, Err(ENODEV)) {
                self.retry = self.runtime.now().saturating_add(1000);
            }
            // Do not move the contract until both pump disables succeeded.
            self.runtime.hw(|h| {
                if h.sink {
                    h.stop().and(h.fast(false))
                } else {
                    Ok(())
                }
            })?;
            if let Ok(s) = src {
                self.fixed(&s, self.seq)?;
            }
        }
        result
    }
    fn apply(&mut self, src: &R::Supply) -> Io<u32> {
        if self.auth.revoking {
            self.revoke()?;
        }
        let c = src.contract()?;
        let pd = matches!(c.kind, 6 | 8);
        let (level, night, camera) = self.runtime.hw(|h| {
            if !h.sink || h.read(FOD)? & 16 == 0 {
                h.report = Default::default();
                return Err(ENODEV);
            }
            let port = (h.read(0x27)? >> 4) & 7;
            h.report = Report::new(c, port);
            h.valid(self.seq)?;
            if h.read(0x4a)? >> 6 == 3 || !matches!(c.online, 1 | 2) {
                return Err(EIO);
            }
            if pd {
                h.hv_off()?;
                h.update(DEVICE_TYPE, 128, 0)?;
            }
            Ok((h.level, h.night, h.flash.camera))
        })?;
        if self.auth.refresh && !self.auth.verifying && self.auth.attempts > 0 && pd {
            self.pause()?;
            let fixed = src.contract()?;
            if fixed.online != 1
                || fixed.mv != fixed.hi
                || !matches!(fixed.mv, 5000 | 9000)
                || fixed.ma < 100
            {
                return Err(EIO);
            }
            self.auth.attempts = self.auth.attempts.saturating_sub(1);
            self.runtime.refresh(self.seq, self.auth.vid == MI)?;
            self.auth.refresh = false;
            self.retry = 0;
            return Ok(0);
        }
        // Fresh voltage/current/temperature only for PPS. This path runs
        // outside the hardware lock and never substitutes a stale sample.
        let g = self.runtime.battery(c.kind == 8 && !self.pps_fault)?;
        let soc_temp_mc = if THERMAL_98C {
            match self.runtime.soc_temp_mc() {
                Some(mc) if self.policy.soc_hot && mc < RELEASE_MC => {
                    self.runtime.confirm_soc_cool()
                }
                sample => sample,
            }
        } else {
            None
        };
        let time = self.runtime.now();
        // Fall back to normal CV as well as a fixed PDO on a pump fault.
        // Do not change the independent adapter authentication result.
        let verified = self.auth.verified && !self.auth.refresh && !self.pps_fault;
        let l = self.policy.limits(
            Sample {
                mv: g.voltage_mv,
                temp: g.temperature_decic,
                soc_temp_mc,
                soc: g.capacity,
                cycles: g.cycle_count,
                level,
                pd,
                verified,
                authentic: g.authenticated,
                night,
                running: self.ramp.running,
            },
            time,
        );
        self.runtime.hw(|h| {
            h.valid(self.seq)?;
            h.fast(l.ffc)
        })?;
        if l.direct
            && !self.pps_fault
            && !self.auth.verifying
            && !self.auth.refresh
            && c.kind == 8
            && !camera
            && time >= self.retry
        {
            // Leave the fixed path untouched until the required pump clients
            // are bound. Subordinate I2C devices can arrive after the PMU.
            let available = self.ramp.mv != 0
                || (self.runtime.snapshot(false).is_ok()
                    && (!l.dual || self.runtime.snapshot(true).is_ok()));
            if available {
                let result = self.pps(src, c, l, &g, level);
                if result.is_err() {
                    self.retry = self.runtime.now().saturating_add(1000);
                }
                return result;
            }
        }
        if c.online == 2 || self.ramp.mv != 0 {
            self.pause()?;
            return Ok(0);
        }
        if pd && (c.mv != c.hi || !matches!(c.mv, 5000 | 9000) || c.ma > c.max) {
            return Err(EIO);
        }
        self.runtime.hw(|h| {
            h.valid(self.seq)?;
            if THERMAL_98C && l.fcc < 100 {
                return h.stop();
            }
            h.qc(c, g.temperature_decic)?;
            h.buck(c, l, &g)
        })?;
        Ok(500)
    }
    fn pps(
        &mut self,
        src: &R::Supply,
        mut c: Contract,
        l: Limits,
        g: &Battery,
        level: usize,
    ) -> Io<u32> {
        let seq = self.seq;
        let vbat = g.voltage_mv;
        let start = self.ramp.mv == 0;
        if start {
            if c.online != 1 {
                return Err(EIO);
            }
            self.runtime.hw(|h| {
                h.valid(seq)?;
                h.stop()?;
                h.program(100, 100, l.cv, 4400, l.ieoc)
            })?;
            self.ramp.requested = true;
            self.write(src, seq, Property::Online, 2)?;
            c = src.contract()?;
        }
        if c.online != 2
            || c.kind != 8
            || c.max < 2000
            || c.mv < c.lo
            || c.mv > c.hi
            || c.ma > c.max
        {
            return Err(EIO);
        }
        let max_mv = if c.hi == 11000 {
            10000
        } else {
            c.hi.min(11000)
        };
        let ma = policy::request_ma(
            c.max,
            if start {
                l.pump_fcc.min(6000)
            } else {
                l.pump_fcc
            },
            start,
        );
        let mut mv = c.mv;
        if start {
            mv = vbat.saturating_mul(2).saturating_add(300) / 20 * 20;
            self.ramp.dual = l.dual;
        } else {
            if c.mv != self.ramp.mv || c.ma != self.ramp.ma {
                return Err(EIO);
            }
            if !self.ramp.running {
                if c.ma > ma {
                    return Err(EBUSY);
                }
                let p = self.runtime.snapshot(false)?;
                // Continuous ADC tracks VBUS even before switching starts.
                let step = policy::tune(p.status, p.vbus_mv, vbat);
                if step != 0 {
                    let next = c.mv.saturating_add(step);
                    if self.ramp.tunes >= 50 || next < c.lo || next > max_mv {
                        return Err(EIO);
                    }
                    self.write(src, seq, Property::Voltage, next.saturating_mul(1000))?;
                    self.ramp.mv = next;
                    self.ramp.tunes = self.ramp.tunes.saturating_add(1);
                    return Ok(100);
                }
                if !p.ready_to_start(c.mv, vbat)
                    || (l.dual && !self.runtime.snapshot(true)?.ready_to_start(c.mv, vbat))
                {
                    return Err(EIO);
                }
                self.runtime.hw(|h| {
                    h.valid(seq)?;
                    if h.level != level || h.flash.camera || h.buck {
                        return Err(EBUSY);
                    }
                    // Stock ch4 is primary (slave); bring ch3 online first
                    // for dual charging with the initial one-pump contract.
                    if l.dual {
                        h.pump(true, true)?;
                        h.valid(seq)?;
                        let master = h.bus.snapshot(true)?;
                        if !master.enabled
                            || master.alarm & 0x80 != 0
                            || (master.part == 0x51
                                && (master.status & 4 == 0 || master.watchdog & 0x8f != 2))
                        {
                            return Err(EIO);
                        }
                    }
                    h.pump(false, true)?;
                    h.valid(seq)?;
                    h.measure(l.dual, c.mv, vbat)?;
                    h.charging(true);
                    Ok(())
                })?;
                self.ramp.running = true;
                self.ramp.dual = l.dual;
                return Ok(100);
            }
            let mut m = self.runtime.hw(|h| {
                h.valid(seq)?;
                if h.flash.camera || h.level != level || h.active == 0 || h.read(CTRL2)? & 1 != 0 {
                    return Err(EBUSY);
                }
                h.measure(self.ramp.dual, c.mv, vbat)
            })?;
            // BQ27Z561 reports charging as negative. Between its refreshes
            // the pump ADC values still reflect the most recent PPS step.
            m.bat = m.bat.max(g.current_ma.saturating_neg());
            m.mv = m.mv.max(vbat);
            if self.policy.feedback(l, m, self.runtime.scene()) {
                self.pause()?;
                return Ok(0);
            }
            if l.dual != self.ramp.dual {
                // Reduce before taking the master offline; enable it before raising current.
                if !l.dual && ma < c.ma {
                    self.write(src, seq, Property::Current, ma.saturating_mul(1000))?;
                    c.ma = ma;
                }
                self.runtime.hw(|h| {
                    h.valid(seq)?;
                    h.pump(true, l.dual)
                })?;
                self.ramp.dual = l.dual;
                self.ramp.ma = c.ma;
                return Ok(100);
            }
            mv = mv
                .saturating_add(policy::voltage_step(m, l, ma))
                .min(max_mv);
        }
        if mv < c.lo || mv > max_mv || mv < vbat.saturating_mul(2) || ma <= 0 {
            return Err(EIO);
        }
        if c.ma != ma {
            self.write(src, seq, Property::Current, ma.saturating_mul(1000))?;
        }
        if c.mv != mv {
            self.write(src, seq, Property::Voltage, mv.saturating_mul(1000))?;
        }
        self.ramp.ma = ma;
        self.ramp.mv = mv;
        // chopin_pd renews stationary PPS contracts before tPPSRequest.
        Ok(if start || vbat >= 4480 {
            100
        } else if vbat >= 4350 {
            200
        } else {
            500
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use policy::*;

    fn pack() -> Sample {
        Sample {
            mv: 3800,
            temp: 250,
            soc: 40,
            pd: true,
            verified: true,
            authentic: true,
            ..Default::default()
        }
    }
    fn limits(s: Sample) -> Limits {
        Policy::default().limits(s, 0)
    }

    #[cfg(not(feature = "thermal_98c"))]
    #[test]
    fn thermal_votes() {
        for (level, expected) in PD.into_iter().enumerate() {
            let l = limits(Sample { level, ..pack() });
            assert_eq!(l.fcc, expected);
            assert_eq!(l.dual, level < 9);
            assert_eq!(l.direct, level < 14 && expected >= 2000);
        }
        assert_eq!(
            limits(Sample {
                level: 16,
                ..pack()
            })
            .fcc,
            0
        );
        assert_eq!(DCP[12..], [1500, 1400, 1200, 1000]);
        assert_eq!(qc_limits(6, 10), (1000, 2500));
        assert_eq!(qc_limits(8, 10), (1500, 2600));
        assert_eq!(qc_limits(10, 13), (1500, 2000));
        assert_eq!(qc_limits(11, 13), (1500, 1300));
        assert_eq!(
            QC2[6..],
            [1400, 1300, 1200, 1100, 1000, 900, 800, 700, 600, 500]
        );
    }

    #[cfg(feature = "thermal_98c")]
    #[test]
    fn max_gear_ignores_all_valid_levels_and_game_scene() {
        let mut h = hardware();
        h.role(false, true).unwrap();
        h.buck = true;
        h.charging = true;
        for level in 0..=16 {
            let l = limits(Sample {
                level,
                soc: 79,
                ..pack()
            });
            assert_eq!((l.fcc, l.pump_fcc), (12_400, 12_400));
            assert!(l.dual && l.direct && l.ffc);
            h.level = level;
            h.valid(1).unwrap();
            h.limit(level).unwrap();
            assert_eq!(h.level, 0);
            assert!(h.buck && h.charging);
        }
        assert_eq!(h.bus.polls.get(), 17);
        assert_eq!(h.limit(17), Err(EINVAL));
        h.live = false;
        assert_eq!(h.limit(16), Err(ENODEV));
        assert_eq!(h.bus.polls.get(), 17);

        let mut p = Policy::default();
        let l = limits(pack());
        for bus in [3200, 2501, 2500] {
            for _ in 0..40 {
                p.feedback(
                    l,
                    Meter {
                        bus,
                        mv: 4100,
                        ..Default::default()
                    },
                    2,
                );
            }
            assert_eq!(p.single, bus == 2500);
        }
    }

    #[cfg(feature = "thermal_98c")]
    #[test]
    fn buck_uses_gear_zero_for_dcp_and_qc() {
        let mut h = hardware();
        h.role(false, true).unwrap();
        h.level = 16;
        h.report.kind = 2;
        let g = Battery {
            authenticated: true,
            ..Default::default()
        };
        for (mv, kind, charge) in [(5000, 0, 2000), (9000, 6, 2500), (9000, 8, 3000)] {
            h.report.mv = mv;
            h.qc_type = kind;
            h.buck(Contract::default(), limits(pack()), &g).unwrap();
            assert_eq!(100 + 50 * i32::from(h.read(0x13).unwrap() >> 2), 1500);
            assert_eq!(100 + 100 * i32::from(h.read(0x17).unwrap() >> 2), charge);
        }
    }

    #[cfg(feature = "thermal_98c")]
    #[test]
    fn soc_cutoff_holds_until_cool_without_overriding_cell_or_pump_limits() {
        let mut p = Policy::default();
        for (soc_temp_mc, expected) in [
            (Some(97_999), 12_400),
            (Some(98_000), 0),
            (Some(101_000), 0),
            (None, 0),
            (Some(95_000), 0),
            (Some(94_999), 12_400),
        ] {
            let l = p.limits(
                Sample {
                    soc_temp_mc,
                    level: 16,
                    running: true,
                    ..pack()
                },
                0,
            );
            assert_eq!((l.fcc, l.pump_fcc), (expected, expected));
            assert_eq!((l.direct, l.ffc), (expected != 0, expected != 0));
        }
        for (temp, fcc, cv) in [
            (-110, 0, 4200),
            (-10, 1000, 4200),
            (50, 3475, 4450),
            (480, 12_400, 4500),
            (490, 2500, 4100),
            (590, 2500, 4100),
            (600, 0, 4100),
        ] {
            let l = limits(Sample {
                temp,
                level: 16,
                soc_temp_mc: Some(35_000),
                ..pack()
            });
            assert_eq!((l.fcc, l.cv), (fcc, cv), "{temp}");
            assert!(!l.direct);
            assert_eq!(l.ffc, temp == 480);
        }
        let idle = engine().runtime.pump_sample(true).unwrap();
        assert!(idle.ready_to_start(7900, 3800));
        for bad in [
            Pump { fault: 1, ..idle },
            Pump {
                alarm: 0x80,
                ..idle
            },
            Pump {
                watchdog: 8,
                ..idle
            },
            Pump {
                tdie_deci_c: 851,
                ..idle
            },
            Pump {
                vbus_mv: 8151,
                ..idle
            },
            Pump {
                vbat_mv: 4490,
                ..idle
            },
            Pump {
                ibus_ma: 3750,
                ..idle
            },
            Pump {
                ibat_ma: 7000,
                ..idle
            },
        ] {
            assert!(!bad.ready_to_start(7900, 3800));
        }
    }

    #[cfg(feature = "thermal_98c")]
    #[test]
    fn hot_plug_blocks_first_tick_then_starts_dual_pps_after_cooldown() {
        for initial in [98_000, 101_000] {
            let mut e = engine();
            e.auth.verified = true;
            e.runtime.soc_temp.set(Some(initial));
            assert_eq!(e.transaction(Engine::tick), Ok(500));
            assert!(e.policy.soc_hot);
            assert_eq!(e.runtime.supply.online(), Ok(1));
            assert_eq!(e.pps_state(), (false, false, false));
            e.runtime.hw(|h| {
                assert!(!h.charging && !h.buck && !h.ffc && h.active == 0);
                assert!(h.bus.pumps.borrow().iter().all(|&(_, on)| !on));
            });

            e.runtime.soc_temp.set(Some(94_999));
            e.runtime.die_temp.set(Some(94_999));
            for _ in 0..3 {
                e.transaction(Engine::tick).unwrap();
            }
            assert!(!e.policy.soc_hot && !e.pps_fault);
            assert_eq!(e.ramp.ma, 6200);
            assert!(e.ramp.dual && e.ramp.running);
            assert!(e.runtime.hw(|h| h.active == 3 && h.ffc && h.charging));
        }
    }

    #[cfg(feature = "thermal_98c")]
    #[test]
    fn virtual_cpu_fallback_cannot_clear_hot_latch_without_lvts() {
        let mut e = engine();
        e.runtime.soc_temp.set(Some(98_000));
        e.tick().unwrap();
        assert!(e.policy.soc_hot);
        e.runtime.soc_temp.set(Some(35_000));
        for die in [None, Some(95_000), Some(94_999)] {
            e.runtime.die_temp.set(die);
            e.runtime.die_reads.set(0);
            e.tick().unwrap();
            assert_eq!(e.runtime.die_reads.get(), 8);
            assert_eq!(e.policy.soc_hot, die != Some(94_999));
            assert_eq!(
                e.runtime.supply.online(),
                Ok(if e.policy.soc_hot { 1 } else { 2 })
            );
        }
    }

    #[cfg(feature = "thermal_98c")]
    #[test]
    fn hot_soc_pauses_active_pps_and_resumes_without_fault() {
        let mut e = engine();
        e.auth.verified = true;
        let fixed = e.runtime.supply.0.get();
        e.runtime.soc_temp.set(Some(97_999));
        for _ in 0..3 {
            e.tick().unwrap();
        }
        assert_eq!(e.ramp.ma, 6200);
        e.runtime.hw(|h| {
            h.limit(16).unwrap();
            assert_eq!(h.active, 3);
            h.bus.pumps.borrow_mut().clear();
        });
        e.runtime.soc_temp.set(Some(98_000));
        assert_eq!(e.tick(), Ok(0));
        assert_eq!(e.runtime.supply.online(), Ok(1));
        assert_eq!(e.pps_state(), (false, false, false));
        e.runtime.hw(|h| {
            assert_eq!(*h.bus.pumps.borrow(), [(true, false), (false, false)]);
            assert_eq!(h.active, 0);
            assert!(!h.charging && !h.ffc && !h.buck);
        });
        // The mock supply changes only the PDO index on exit. Publish its settled values.
        e.runtime.supply.0.set(fixed);
        for temp in [None, Some(95_000), Some(35_000)] {
            e.runtime.soc_temp.set(temp);
            assert_eq!(e.tick(), Ok(500));
            assert_eq!(e.runtime.supply.online(), Ok(1));
            assert!(e.runtime.hw(|h| !h.charging && h.active == 0));
            assert!(!e.pps_fault);
        }
        e.runtime.soc_temp.set(Some(94_999));
        e.runtime.die_temp.set(Some(94_999));
        for _ in 0..3 {
            e.tick().unwrap();
        }
        assert_eq!(e.ramp.ma, 6200);
        assert!(e.ramp.dual && e.ramp.running && !e.pps_fault);
        assert!(e.runtime.hw(|h| h.active == 3 && h.ffc && h.charging));
    }

    #[cfg(feature = "thermal_98c")]
    #[test]
    fn hot_soc_stops_buck_before_qc_and_survives_a_cable_change() {
        let mut e = engine();
        e.runtime.supply.0.set(Contract {
            online: 1,
            kind: 5,
            mv: 5000,
            ma: 500,
            ..Default::default()
        });
        e.runtime.hw(|h| {
            h.bus.regs.insert((PMU, 0x27), 4 << 4);
            h.bind_xm().unwrap();
            h.bus.regs.insert((XM, 0x11), 6);
        });
        assert_eq!(e.tick(), Ok(500));
        e.runtime.hw(|h| {
            assert!(h.buck && h.charging);
            h.bus.time = 20_000;
            h.bus.io.log.clear();
        });
        for temp in [Some(98_000), None, Some(95_000)] {
            e.runtime.soc_temp.set(temp);
            assert_eq!(e.tick(), Ok(500));
            e.runtime.hw(|h| {
                assert!(!h.buck && !h.charging && !h.hv);
                assert!(h.bus.io.log.iter().all(|(addr, _, _)| *addr != XM));
            });
        }
        e.runtime.soc_temp.set(Some(94_999));
        e.runtime.die_temp.set(Some(94_999));
        assert_eq!(e.tick(), Ok(500));
        assert!(e.runtime.hw(|h| h.buck && h.charging && h.hv));
        e.runtime.soc_temp.set(Some(98_000));
        e.tick().unwrap();
        assert!(e.runtime.hw(|h| !h.hv && !h.buck));
        e.runtime.epoch.set(2);
        e.transaction(|e| {
            assert!(e.policy.soc_hot);
            Ok(())
        })
        .unwrap();
    }

    #[test]
    fn jeita_hysteresis() {
        let mut p = Policy::default();
        for (temp, ma) in [
            (-110, 0),
            (-90, 0),
            (-80, 1000),
            (10, 1000),
            (20, 2500),
            (60, 2500),
            (70, 3475),
            (110, 3475),
            (120, 5958),
            (170, 5958),
            (180, 12400),
            (480, 12400),
            (490, 2500),
            (470, 2500),
            (460, 12400),
            (600, 0),
            (580, 0),
            (570, 2500),
        ] {
            assert_eq!(p.limits(Sample { temp, ..pack() }, 0).fcc, ma, "{temp}");
        }
        assert_eq!(
            limits(Sample {
                temp: 490,
                ..pack()
            })
            .cv,
            4100
        );
    }
    #[test]
    fn cold_taper() {
        let mut p = Policy::default();
        let mut s = Sample {
            temp: -50,
            mv: 4190,
            ..pack()
        };
        assert_eq!(p.limits(s, 0).cv, 4200);
        s.mv = 4191;
        assert_eq!(p.limits(s, 10000).fcc, 990);
        for i in 2..=30 {
            p.limits(s, i * 10000);
        }
        s.mv = 4141;
        assert_eq!(p.limits(s, 310000).fcc, 744);
        s.mv = 4140;
        assert_eq!(p.limits(s, 320000).fcc, 1000);
    }
    #[test]
    fn ffc_termination_and_cv() {
        let mut p = Policy::default();
        for (mv, cv) in [
            (4400, 4500),
            (4475, 4500),
            (4476, 4490),
            (4446, 4490),
            (4445, 4500),
        ] {
            let l = p.limits(Sample { mv, ..pack() }, 0);
            assert!(l.ffc);
            assert_eq!((l.cv, l.pump_cv, l.ieoc), (cv, 4480, 700));
        }
        assert_eq!(
            limits(Sample {
                temp: 350,
                ..pack()
            })
            .ieoc,
            850
        );
        for s in [
            Sample { soc: 95, ..pack() },
            Sample {
                verified: false,
                ..pack()
            },
            Sample {
                authentic: false,
                ..pack()
            },
            Sample {
                night: true,
                ..pack()
            },
            Sample {
                temp: 150,
                ..pack()
            },
        ] {
            let l = limits(s);
            assert!(!l.ffc);
            assert_eq!((l.cv, l.pump_cv, l.ieoc), (4450, 4450, 150));
        }
    }
    #[test]
    fn aging_and_recovery() {
        let mut p = Policy::default();
        let mut s = Sample {
            mv: 4141,
            cycles: 200,
            ..pack()
        };
        assert_eq!(p.limits(s, 0).fcc, 12400);
        s.cycles = 201;
        assert_eq!(p.limits(s, 10000).fcc, 12200);
        assert_eq!(p.limits(s, 10500).fcc, 12200);
        for (i, mv, floor) in [(1, 4141, 8937), (2, 4291, 7447), (3, 4391, 5958)] {
            s.mv = mv;
            for n in 0..20 {
                p.limits(s, (i * 20 + n) * 10000);
            }
            assert_eq!(p.limits(s, (i * 20 + 19) * 10000).fcc, floor);
        }
        for (i, mv, ma) in [
            (80, 4250, 5958),
            (81, 4249, 7447),
            (82, 4149, 8937),
            (83, 3999, 12400),
        ] {
            s.mv = mv;
            assert_eq!(p.limits(s, i * 10000).fcc, ma);
        }
        assert_eq!(
            limits(Sample {
                mv: 4191,
                cycles: 200,
                ..pack()
            })
            .fcc,
            12300
        );
    }
    #[test]
    fn pump_entry_and_session_ceilings() {
        let mut p = Policy::default();
        for (temp, eligible) in [
            (50, false),
            (69, false),
            (70, true),
            (480, false),
            (461, false),
            (460, true),
        ] {
            assert_eq!(p.limits(Sample { temp, ..pack() }, 0).direct, eligible);
        }
        for s in [
            Sample { soc: 95, ..pack() },
            Sample { mv: 3499, ..pack() },
            Sample { mv: 4451, ..pack() },
            Sample {
                authentic: false,
                ..pack()
            },
        ] {
            assert!(!limits(s).direct);
        }
        assert_eq!(limits(pack()).pump_fcc, 12400);
        assert_eq!(
            limits(Sample {
                verified: false,
                ..pack()
            })
            .pump_fcc,
            4800
        );
        assert_eq!(limits(Sample { soc: 80, ..pack() }).pump_fcc, 6000);
        assert_eq!(request_ma(6200, 12400, false), 6200);
        assert_eq!(request_ma(3000, 12400, false), 2900);
        assert_eq!(request_ma(2000, 12400, false), 1500);
        assert_eq!(request_ma(6200, 4800, true), 2400);
    }
    #[cfg(not(feature = "thermal_98c"))]
    #[test]
    fn game_scene_and_pump_hysteresis() {
        let l = limits(pack());
        let mut p = Policy::default();
        let mut m = Meter {
            bus: 3200,
            mv: 4100,
            ..Default::default()
        };
        for _ in 0..40 {
            p.feedback(l, m, 0);
        }
        assert!(!p.single);
        for _ in 0..39 {
            p.feedback(l, m, 2);
        }
        assert!(!p.single);
        p.feedback(l, m, 2);
        assert!(p.single);
        m.bus = 3551;
        p.feedback(Limits { dual: false, ..l }, m, 2);
        assert!(!p.single);
    }
    #[test]
    fn per_pump_guards() {
        let p = Meter {
            bus: 3100,
            bat: 6200,
            mv: 4480,
            ..Default::default()
        };
        let ok = |m, die, bus, gauge| pump_safe(m, die, bus, 9300, gauge);
        assert!(ok(
            Meter {
                bus: -100,
                bat: -200,
                ..p
            },
            500,
            9300,
            4480
        ));
        assert!(ok(p, 850, 9550, 4480));
        assert!(!ok(p, 851, 9300, 4480));
        assert!(!ok(p, 0, 9300, 4480));
        assert!(!ok(p, 500, 9551, 4480));
        assert!(ok(p, 500, 9300, 4130));
        assert!(!ok(p, 500, 9300, 4129));
        assert!(ok(Meter { mv: 4599, ..p }, 500, 9300, 4599));
        assert!(!ok(p, 500, 9300, 4600));
        for bad in [
            Meter { bus: -101, ..p },
            Meter { bat: -201, ..p },
            Meter { bus: 3750, ..p },
            Meter { bat: 7000, ..p },
            Meter { mv: 4600, ..p },
        ] {
            assert!(!ok(bad, 500, 9300, 4480));
        }
    }
    #[test]
    fn sc_ramp_uses_cv_headroom_despite_gauge_lag() {
        let mut l = limits(pack());
        l.pump_fcc = 6200;
        let mut m = Meter {
            sc: true,
            bus: 1356,
            bat: 2182,
            ..Meter::default()
        };
        assert_eq!(l.pump_cv, 4480);
        for (mv, gauge, want) in [
            (4493, 4426, -20),
            (4480, 4426, 0),
            (4470, 4271, 0),
            (4469, 4426, 20),
            (4460, 4426, 40),
            (4450, 4426, 60),
            (4440, 4330, 80),
            (4430, 4330, 100),
            (4276, 4154, 100),
        ] {
            m.mv = mv;
            assert!(pump_safe(m, 485, 9026, 9160, gauge));
            assert_eq!(voltage_step(m, l, 3100), want);
            m.alarm = true;
            assert_eq!(voltage_step(m, l, 3100), -20);
            m.alarm = false;
        }
        m.mv = 4469;
        m.sc = false;
        assert_eq!(voltage_step(m, l, 3100), 100);
        m.sc = true;
        for cv in [4450, 4480] {
            l.pump_cv = cv;
            for mv in 3400..4600 {
                m.mv = mv;
                let step = voltage_step(m, l, 3100);
                if mv > cv {
                    assert_eq!(step, -20);
                } else if mv >= cv - 10 {
                    assert_eq!(step, 0);
                } else {
                    assert_eq!(step % 20, 0);
                    assert!((20..=100).contains(&step));
                    assert!(mv + step / 2 <= cv);
                }
            }
        }
    }

    #[test]
    fn pps_tune_and_feedback() {
        assert_eq!(tune(0, 8249, 4000), 20);
        assert_eq!(tune(0, 8250, 4000), 0);
        assert_eq!(tune(0x20, 8300, 4000), 20);
        assert_eq!(tune(0x10, 8300, 4000), -20);
        let l = limits(pack());
        let mut m = Meter {
            mv: 4000,
            bus: 3100,
            bat: 6100,
            ..Default::default()
        };
        assert_eq!(voltage_step(m, l, 6200), 100);
        m.bus = 6150;
        assert_eq!(voltage_step(m, l, 6200), 0);
        m.alarm = true;
        assert_eq!(voltage_step(m, l, 6200), -20);
        let mut p = Policy::default();
        m.mv = 4479;
        m.bat = 2099;
        for _ in 0..51 {
            assert!(!p.feedback(l, m, 0));
        }
        assert!(p.feedback(l, m, 0));
    }
    #[test]
    fn batterysecret_payloads() {
        assert_eq!(vdm(b"1,null\0\0"), Some((1, [0; 4], 0)));
        assert_eq!(vdm(b"6,01020304\0\0"), Some((6, [0x04030201, 0, 0, 0], 1)));
        assert_eq!(vdm(b"1,null\n"), Some((1, [0; 4], 0)));
        assert_eq!(
            vdm(b"5,01020304aAbBcCdD12345678ff000001"),
            Some((5, [0x01020304, 0xaabbccdd, 0x12345678, 0xff000001], 4))
        );
        assert_eq!(vdm(b"6,01020304"), Some((6, [0x04030201, 0, 0, 0], 1)));
        for bad in [
            "5,null", "4,abcd", "4,", "6,null", "7,fff", "4,zz", "9", "1,null,2",
        ] {
            assert_eq!(vdm(bad.as_bytes()), None);
        }
    }
    #[test]
    fn single_flash_dual_led_table() {
        for duty in 0..35 {
            let code = strobe_code(duty);
            let ua = if code & 128 != 0 {
                25000 + i32::from(code & 127) * 6250
            } else {
                // mt6360_transform_strb_cur uses a 50 mA base above 750 mA.
                50000 + i32::from(code) * 12500
            };
            assert_eq!(duty_ma(duty) * 1000, ua);
        }
        assert_eq!(strobe_code(29), 0xf4);
        assert_eq!(strobe_code(30), 0x3c);
        assert_eq!(duty_ma(34), 1000);
    }

    use crate::hw_traits::{HwError, HwResult};
    use crate::mock::{MockDelay, MockI2c};
    use core::cell::{Cell, RefCell};
    use std::{collections::BTreeMap, rc::Rc, vec, vec::Vec};

    #[derive(Default)]
    struct Chip {
        io: MockI2c,
        delay: MockDelay,
        time: u64,
        scheduled: Cell<u32>,
        polls: Cell<u32>,
        leds: Cell<[u32; 5]>,
        regs: BTreeMap<(u16, u8), u8>,
        pumps: RefCell<Vec<(bool, bool)>>,
        vbus: i32,
        fail_master: bool,
        reject_enable: Option<bool>,
        xm_vin: u16,
    }
    impl I2cBus for Chip {
        fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
            assert!(matches!(addr, 0x34 | 0x35));
            let reg = tx[0];
            // XMUSB350 0x11 and 0x12 are separate word commands.
            if addr == XM && reg == 0x12 && self.io.replies.is_empty() {
                self.io
                    .replies
                    .push_back(Ok(self.xm_vin.to_be_bytes().to_vec()));
            }
            if self.io.replies.is_empty() {
                self.io.replies.push_back(Ok((0..rx.len())
                    .map(|i| *self.regs.get(&(addr, reg + i as u8)).unwrap_or(&0))
                    .collect()));
            }
            self.io.write_read(addr, tx, rx)?;
            if let [_, value] = tx {
                self.regs.insert((addr, reg), *value);
            }
            Ok(())
        }
    }
    impl Delay for Chip {
        fn delay_us(&mut self, us: u32) {
            self.delay.delay_us(us)
        }
    }
    impl Telemetry for Chip {
        fn now(&self) -> u64 {
            self.time
        }
        fn session(&self) -> u32 {
            1
        }
        fn pump_sample(&self, master: bool) -> Io<Pump> {
            Ok(Pump {
                present: true,
                enabled: true,
                master,
                vbus_mv: self.vbus,
                vbat_mv: 3800,
                ibus_ma: 1000,
                ibat_ma: 1950,
                tdie_deci_c: 350,
                ..Pump::default()
            })
        }
    }
    impl Backend for Chip {
        fn pump_enable(&self, master: bool, on: bool) -> i32 {
            self.pumps.borrow_mut().push((master, on));
            if (self.fail_master && master) || (on && self.reject_enable == Some(master)) {
                EIO
            } else {
                0
            }
        }
        fn set_charging(&self, _: bool) -> i32 {
            0
        }
        fn set_fast(&self, _: bool) -> i32 {
            0
        }
        fn request_poll(&self) {
            self.polls.set(self.polls.get() + 1);
        }
        fn sync_brightness(&self, values: [u32; 5]) {
            self.leds.set(values);
        }
        fn arm_timeout(&self, ms: u32) {
            self.scheduled.set(ms)
        }
    }
    fn hardware() -> Hardware<Chip> {
        let mut h = Hardware::<Chip>::default();
        h.bus.regs.insert((PMU, 0), 0x53);
        h.init().unwrap();
        h.live = true;
        h
    }
    #[test]
    fn id_and_readback_fail_closed() {
        let mut h = Hardware::<Chip>::default();
        assert_eq!(h.init(), Err(ENODEV));
        assert!(!h.initialized);
        assert_eq!(h.bus.io.log, [(0x34, vec![0], 1)]);
        h.bus
            .io
            .replies
            .extend([Ok(vec![0x80]), Ok(vec![]), Ok(vec![0x80])]);
        assert_eq!(h.update(CTRL1, 1, 1), Err(EIO));
        assert_eq!(h.bus.io.log[2].1, [CTRL1, 0x81]);
        h.bus.io.replies.push_back(Err(HwError::Timeout));
        assert_eq!(h.bind_xm(), Err(-110));
        assert!(!h.xm);
    }
    #[test]
    fn charger_init_and_field_saturation() {
        let mut h = hardware();
        for (reg, val) in [
            (0x61, 0x60),
            (0x19, 0x18),
            (0x15, 92),
            (0x1a, 4),
            (0x73, 11),
            (0x13, 32),
            (0x17, 76),
            (0x14, 110),
            (0x16, 10),
            (0x12, 0x1a),
        ] {
            assert_eq!(h.bus.regs[&(PMU, reg)], val);
        }
        h.program(i32::MAX, i32::MIN, 5000, 0, 900).unwrap();
        assert_eq!(h.read(0x13), Ok(252));
        assert_eq!(h.read(0x17), Ok(0));
        assert_eq!(h.read(0x14), Ok(162));
        assert_eq!(h.read(0x16), Ok(0));
        assert_eq!(h.read(0x19), Ok(248));
    }
    #[test]
    fn source_interlock_and_buck_ramp() {
        let mut h = hardware();
        h.bus.regs.insert((PMU, FOD), 16);
        assert_eq!(h.role(true, false), Err(EBUSY));
        assert!(!h.source);
        h.role(false, true).unwrap();
        assert!(h.sink && !h.source);
        h.bus.regs.insert((PMU, CTRL2), 0x1b);
        h.bus.regs.insert((PMU, FOD), 0);
        h.role(true, false).unwrap();
        assert_eq!(h.read(0x17), Ok(16));
        assert_eq!(h.bus.delay.elapsed_us, 60_000);
        assert!(h.source && !h.sink);
        h.role(false, false).unwrap();
        assert_eq!(h.read(CTRL1), Ok(0));
        assert_eq!(h.role(true, true), Err(EBUSY));
    }
    #[test]
    fn both_pumps_attempt_disable_even_on_error() {
        let mut h = hardware();
        h.bus.pumps.borrow_mut().clear();
        h.bus.fail_master = true;
        assert_eq!(h.stop(), Err(EIO));
        assert!(h.pending);
        assert_eq!(*h.bus.pumps.borrow(), [(true, false), (false, false)]);
        h.bus.fail_master = false;
        h.stop().unwrap();
        assert!(!h.pending);
    }
    #[test]
    fn apsd_requires_delay_and_two_matching_adcs() {
        let mut h = hardware();
        h.bind_xm().unwrap();
        h.role(false, true).unwrap();
        let c = Contract {
            online: 1,
            kind: 5,
            ma: 500,
            ..Default::default()
        };
        h.report = Report::new(c, 4);
        h.bus.regs.insert((XM, 0x11), 6);
        h.bus.time = 19999;
        h.qc(c, 250).unwrap();
        assert!(!h.hv);
        h.bus.time = 20000;
        h.qc(c, 250).unwrap();
        assert!(h.hv);
        h.bus.xm_vin = 264;
        h.bus.vbus = 5000;
        h.qc(c, 250).unwrap();
        assert_eq!(h.bus.regs[&(XM, 2)], 2);
        h.bus.vbus = 9000;
        assert_eq!(h.qc(c, 250), Err(EIO));
        assert_eq!(h.report.mv, 5000);
        h.bus.xm_vin = 474;
        h.qc(c, 250).unwrap();
        assert_eq!(h.report.mv, 9000);
        h.qc(c, 441).unwrap();
        assert_eq!(h.bus.regs[&(XM, 5)], 0);
        h.unbind_xm();
        assert!(!h.xm);
    }
    #[test]
    fn dual_led_staging_preserves_other_channel() {
        let mut h = hardware();
        for (id, value) in [(0, 100), (1, 50), (2, 1), (3, 1)] {
            h.brightness(id, value).unwrap();
        }
        assert_eq!(h.read(0x75), Ok(6));
        assert_eq!(h.read(0x79), Ok(2));
        assert_eq!(h.read(0x7e), Ok(11));
        h.brightness(2, 0).unwrap();
        assert_eq!(h.read(0x7e), Ok(9));
        h.brightness(3, 0).unwrap();
        assert_eq!(h.read(0x7e), Ok(0));
    }
    #[test]
    fn camera_and_strobe_publish_confirmed_brightness() {
        let mut h = hardware();
        h.ioctl(110, 0).unwrap();
        assert_eq!(h.bus.leds.get(), [0; 5]);
        h.ioctl(115, 1).unwrap();
        assert_eq!(h.bus.leds.get(), [25, 25, 1, 1, 25]);
        h.ioctl(110, 3).unwrap();
        assert_eq!(h.bus.leds.get(), [100, 100, 1, 1, 100]);
        h.ioctl(115, 0).unwrap();
        assert_eq!(h.bus.leds.get(), [0; 5]);
        h.flash_store(b"flashlight_strobe", b"0 1 0 2 50\n")
            .unwrap();
        assert_eq!(h.read(0x7e), Ok(9));
        assert_eq!(h.bus.leds.get(), [0, 75, 0, 1, 75]);
        h.bus.time = 50;
        h.bus.io.replies.push_back(Err(HwError::Io));
        h.timeout();
        assert_eq!(h.bus.leds.get(), [0, 75, 0, 1, 75]);
        h.bus.time = 60;
        h.timeout();
        assert_eq!(h.bus.leds.get(), [0; 5]);
        h.flash_store(b"flashlight_strobe", b"0 0 0 34 800")
            .unwrap();
        assert_eq!(h.bus.scheduled.get(), 400);
        assert_eq!(h.bus.leds.get(), [255, 0, 1, 0, 255]);
        h.flash_store(b"flashlight_strobe", b"0 0 0 -1 0").unwrap();
        assert_eq!(h.bus.leds.get(), [0; 5]);
    }

    #[test]
    fn flash_disable_blocks_ioctl_led_and_strobe() {
        let mut h = hardware();
        h.ioctl(115, 1).unwrap();
        h.flash_store(b"flashlight_sw_disable", b"0 1").unwrap();
        assert_eq!(h.read(0x7e), Ok(0));
        assert_eq!(h.bus.leds.get(), [0; 5]);
        assert_eq!(h.ioctl(115, 1), Err(EBUSY));
        assert_eq!(h.brightness(7, 100), Err(EBUSY));
        assert_eq!(
            h.flash_store(b"flashlight_strobe", b"0 1 0 1 10"),
            Err(EBUSY)
        );
        assert_eq!(h.flash_store(b"flashlight_sw_disable", b"1 0"), Err(EINVAL));
        assert_eq!(h.read(0x7e), Ok(0));
        h.flash_store(b"flashlight_sw_disable", b"0 0").unwrap();
        h.ioctl(115, 1).unwrap();
        assert_eq!(h.read(0x7e), Ok(11));
    }

    #[test]
    fn flash_records_validate_before_mutating_and_use_live_flags() {
        assert_eq!(record(b"1 0 2\0\0"), Ok([1, 0, 2]));
        let mut h = hardware();
        for bad in [
            b"1 0 0 1 20".as_slice(),
            b"0 2 0 1 10",
            b"0 0 1 1 10",
            b"0 1 0 35 10",
            b"0 0 0 -2 100",
            b"0 0 0 1 3001",
            b"0 0 0 3 -1",
            b"0 0 0 1",
            b"0 0 0 1 2 3",
            b"0 0 0 1 9999999999",
        ] {
            assert_eq!(h.flash_store(b"flashlight_strobe", bad), Err(EINVAL));
        }
        assert_eq!(h.read(0x7e), Ok(0));
        assert_eq!(h.flash.pt, [0, 0, 0, 1]);
        h.flash_store(b"flashlight_pt", b"2 1 1 0").unwrap();
        assert_eq!(h.flash_store(b"flashlight_pt", b"0 0 2 0"), Err(EINVAL));
        assert_eq!(h.flash.pt, [2, 1, 1, 0]);
        h.flash_store(b"flashlight_current", b"0 1 0").unwrap();
        assert_eq!(h.flash.selected, 1);
        assert_eq!(h.flash_ready(), Ok([1, 1]));
        h.flash_store(b"flashlight_charger", b"0 1 0 0").unwrap();
        assert_eq!(h.flash_ready(), Ok([1, 0]));
        h.bus.regs.insert((PMU, 0xe1), 8);
        assert_eq!(h.flash_ready(), Ok([0, 0]));
        h.bus.regs.insert((PMU, 0xe1), 0);
        h.bus.regs.insert((PMU, 0xe9), 0xff);
        assert_eq!(h.flash_fault(), Ok(0xc8));
        assert_eq!(h.flash_ready(), Ok([0, 0]));
    }

    #[test]
    fn ioctl_flash_deadline_and_dark_retry() {
        let mut h = hardware();
        h.open();
        h.ioctl(30, 1).unwrap();
        h.ioctl(215, 1).unwrap();
        h.ioctl(100, 40).unwrap();
        h.ioctl(110, 34).unwrap();
        h.ioctl(115, 1).unwrap();
        assert!(h.flash.camera);
        assert_eq!(h.read(0x7e), Ok(7));
        for reg in [0x74, 0x78] {
            assert_eq!(h.read(reg), Ok(strobe_code(34)));
        }
        h.bus.time = 30;
        h.timeout();
        assert_eq!(h.bus.scheduled.get(), 10);
        h.bus.time = 40;
        h.bus.io.replies.push_back(Err(HwError::Io));
        h.timeout();
        assert_eq!(h.flash.deadline, 50);
        h.bus.time = 50;
        h.timeout();
        assert_eq!(h.read(0x7e), Ok(0));
        h.release().unwrap();
        assert!(!h.flash.camera);
    }
    #[test]
    fn elevated_rp_overrides_nonstandard_but_never_data_hosts() {
        let mut h = hardware();
        h.bind_xm().unwrap();
        h.role(false, true).unwrap();
        h.bus.time = 20000;
        h.bus.regs.insert((XM, 0x11), 7);
        for ma in [1500, 3000] {
            let c = Contract {
                online: 1,
                kind: 5,
                ma,
                max: ma,
                ..Default::default()
            };
            for (port, kind, limit) in [(2, 1, 500), (5, 3, 1500), (3, 5, ma), (0, 5, ma)] {
                h.report = Report::new(c, port);
                let r = h.report;
                assert_eq!((r.kind, r.ma, r.mv), (kind, limit, 5000));
                assert_eq!(r.online(true, false), kind == 5);
                assert_eq!(r.online(false, false), kind != 5);
                assert_eq!(r.pd_active(), 0);
                assert_eq!(r.quick_charge(true, false, 0), 0);
                h.qc(c, 250).unwrap();
                assert!(!h.hv);
            }
        }
    }
    #[test]
    fn pd_uses_usb_supply_and_dedicated_chargers_use_mains() {
        for (online, kind) in [(1, 6), (2, 8)] {
            let c = Contract {
                online,
                kind: 8,
                mv: 9000,
                ma: 3000,
                ..Default::default()
            };
            let r = Report::new(c, 3);
            assert_eq!((r.kind, r.mv, r.ma), (kind, 9000, 3000));
            assert!(r.online(false, false) && !r.online(true, false));
            assert_eq!(r.pd_active(), online);
            assert!(!r.online(true, true) && !r.online(false, true));
            assert_eq!(r.quick_charge(true, false, 0), 1);
        }
        let mut r = Report::new(Contract::default(), 4);
        for mv in [5000, 9000] {
            r.mv = mv;
            assert!(r.online(true, false) && !r.online(false, false));
            assert_eq!(r.quick_charge(true, false, 0), i32::from(mv == 9000));
        }
    }
    #[test]
    fn supply_reporting_and_apdo_tiers() {
        let mut c = Contract {
            online: 1,
            kind: 5,
            ma: 500,
            ..Default::default()
        };
        for (port, kind, ma) in [
            (0, 0, 500),
            (2, 1, 500),
            (3, 1, 1000),
            (4, 2, 2000),
            (5, 3, 1500),
            (6, 2, 2000),
        ] {
            let r = Report::new(c, port);
            assert_eq!((r.kind, r.ma), (kind, ma));
        }
        c.ma = 1500;
        assert_eq!(Report::new(c, 4).kind, 5);
        c.kind = 8;
        c.online = 2;
        let r = Report::new(c, 4);
        assert_eq!(r.quick_charge(true, true, 67), 4);
        assert_eq!(r.quick_charge(true, false, 67), 1);
        assert_eq!(r.quick_charge(false, true, 67), 0);
        assert_eq!(
            [49, 50, 54, 55, 60, 65, 68].map(tier),
            [49, 50, 50, 55, 67, 65, 67]
        );
    }
    #[derive(Default, Clone)]
    struct Supply(Rc<Cell<Contract>>);
    impl Source for Supply {
        fn online(&self) -> Io<i32> {
            Ok(self.0.get().online)
        }
        fn contract(&self) -> Io<Contract> {
            Ok(self.0.get())
        }
        fn set(&self, prop: Property, value: i32) -> Io {
            let mut c = self.0.get();
            match prop {
                Property::Online => {
                    c.online = value;
                    c.hi = if value == 1 { 9000 } else { 11000 };
                }
                Property::Voltage => c.mv = value / 1000,
                Property::Current => c.ma = value / 1000,
            }
            self.0.set(c);
            Ok(())
        }
    }
    #[derive(Default)]
    struct System {
        hw: RefCell<Hardware<Chip>>,
        supply: Supply,
        epoch: Cell<u32>,
        reply: usize,
        revoked: Cell<bool>,
        refreshed: Cell<bool>,
        fail_feedback: Cell<bool>,
        bad_idle_adc: Cell<Option<bool>>,
        soc_temp: Cell<Option<i32>>,
        die_temp: Cell<Option<i32>>,
        die_reads: Cell<usize>,
    }
    impl Telemetry for System {
        fn now(&self) -> u64 {
            0
        }
        fn session(&self) -> u32 {
            self.epoch.get()
        }
        fn pump_sample(&self, master: bool) -> Io<Pump> {
            Ok(Pump {
                master,
                present: true,
                enabled: false,
                part: 0x51,
                tdie_deci_c: 350,
                vbat_mv: if self.bad_idle_adc.get() == Some(master) {
                    4200
                } else {
                    3800
                },
                vbus_mv: 7900,
                ..Pump::default()
            })
        }
    }
    impl Runtime for System {
        type Bus = Chip;
        type Supply = Supply;
        fn hw<T>(&self, f: impl FnOnce(&mut Hardware<Chip>) -> T) -> T {
            f(&mut self.hw.borrow_mut())
        }
        fn source(&self) -> Io<Supply> {
            Ok(self.supply.clone())
        }
        fn battery(&self, pps: bool) -> Io<Battery> {
            if pps && self.fail_feedback.get() {
                return Err(EIO);
            }
            Ok(Battery {
                authenticated: true,
                voltage_mv: 3800,
                capacity: 40,
                temperature_decic: 250,
                ..Battery::default()
            })
        }
        fn soc_temp_mc(&self) -> Option<i32> {
            assert!(THERMAL_98C && self.hw.try_borrow_mut().is_ok());
            self.soc_temp.get()
        }
        fn confirm_soc_cool(&self) -> Option<i32> {
            assert!(THERMAL_98C && self.hw.try_borrow_mut().is_ok());
            crate::soc_thermal::peak(|_| {
                self.die_reads.set(self.die_reads.get() + 1);
                self.die_temp.get()
            })
        }
        fn scene(&self) -> i32 {
            0
        }
        fn info(&self) -> Info {
            Info {
                attached: true,
                is_sink: true,
                pd_ready: true,
                session_seq: self.session(),
                ..Info::default()
            }
        }
        fn identity(&self) -> Io<(u16, u16)> {
            Ok((0x2717, 1))
        }
        fn revoke(&self, seq: u32) {
            assert_eq!(seq, self.session());
            self.revoked.set(true)
        }
        fn refresh(&self, seq: u32, mi: bool) -> Io {
            assert_eq!(seq, self.session());
            assert!(mi);
            self.refreshed.set(true);
            Ok(())
        }
        fn vendor(&self, seq: u32, header: u32, words: &[u32], resp: &mut [u32; 7]) -> Io<usize> {
            assert_eq!(seq, self.session());
            assert_eq!(header, 0x27170105);
            assert_eq!(words.len(), 4);
            *resp = [header, 1, 2, 3, 4, 0, 0];
            Ok(self.reply)
        }
    }
    fn engine() -> Engine<System> {
        let mut e = Engine::<System>::default();
        let mut h = hardware();
        h.role(false, true).unwrap();
        h.bus.regs.insert((PMU, FOD), 16);
        h.bus.vbus = 7900;
        e.runtime.hw.replace(h);
        e.runtime.epoch.set(1);
        e.runtime.supply.0.set(Contract {
            online: 1,
            kind: 8,
            mv: 9000,
            ma: 3000,
            lo: 3300,
            hi: 9000,
            max: 6200,
        });
        e.runtime.reply = 5;
        e.transaction(|_| Ok(())).unwrap();
        e
    }
    const CHALLENGE: &[u8] = b"5,000102030405060708090a0b0c0d0e0f";
    #[test]
    fn live_rp_and_data_host_limits_reach_the_buck() {
        let mut e = engine();
        for (port, ma, limit) in [
            (3, 3000, 3000),
            (3, 1500, 1500),
            (2, 500, 500),
            (5, 3000, 1500),
        ] {
            e.runtime.supply.0.set(Contract {
                online: 1,
                kind: 5,
                mv: 5000,
                ma,
                lo: 5000,
                hi: 5000,
                max: ma,
            });
            e.runtime.hw(|h| {
                h.bus.regs.insert((PMU, 0x27), port << 4);
            });
            assert_eq!(e.tick(), Ok(500));
            e.runtime.hw(|h| {
                assert_eq!(h.report.ma, limit);
                assert_eq!(100 + 50 * i32::from(h.read(0x13).unwrap() >> 2), limit);
            });
        }
    }

    #[test]
    fn authentication_requires_complete_read_in_this_session() {
        let mut e = engine();
        e.runtime.reply = 4;
        e.command(CHALLENGE).unwrap();
        assert_eq!(e.auth.response(true).0, 9);
        assert_eq!(e.verdict(b"1"), Err(ESTALE));
        e.runtime.reply = 5;
        e.command(CHALLENGE).unwrap();
        assert_eq!(e.verdict(b"1"), Err(ESTALE));
        e.command(CHALLENGE).unwrap();
        assert_eq!(e.auth.response(true), (5, [1, 2, 3, 4]));
        assert_eq!(
            e.transaction(|e| {
                e.runtime.epoch.set(2);
                Ok(())
            }),
            Err(ESTALE)
        );
        assert_eq!(e.transaction(|e| e.verdict(b"1")), Err(ESTALE));
        assert!(!e.auth.verified);
    }
    #[test]
    fn verified_fixed_refresh_then_dual_pump_ramp() {
        let mut e = engine();
        e.command(CHALLENGE).unwrap();
        e.auth.response(true);
        let mut verdict = [0; 70];
        verdict[0] = b'1';
        e.verdict(crate::hw_traits::sysfs_text(&verdict)).unwrap();
        assert!(e.auth.refresh && e.auth.verified);
        assert_eq!(e.tick(), Ok(0));
        assert!(e.runtime.refreshed.get() && !e.auth.refresh);
        assert_eq!(e.tick(), Ok(100));
        assert_eq!((e.ramp.mv, e.ramp.ma), (7900, 3000));
        assert_eq!(e.tick(), Ok(100));
        assert!(e.ramp.dual && e.ramp.running);
        assert_eq!(e.runtime.hw(|h| h.active), 3);
        e.tick().unwrap();
        assert_eq!(e.ramp.ma, 6200);
        e.input_suspend(true).unwrap();
        assert_eq!(e.runtime.hw(|h| h.active), 0);
        assert_eq!(e.runtime.supply.online(), Ok(1));
        assert_eq!(e.runtime.hw(|h| h.read(CTRL1)), Ok(4));
    }
    #[test]
    fn broken_initial_apdo_falls_back_without_contract_churn() {
        let mut e = engine();
        e.auth.verified = true;
        let fixed = e.runtime.supply.0.get();
        e.runtime.supply.0.set(Contract { max: 1500, ..fixed });
        assert_eq!(e.tick(), Err(EIO));
        assert_eq!(e.runtime.supply.online(), Ok(1));
        assert!(e.pps_fault);
        assert_eq!(e.runtime.hw(|h| h.active), 0);
        e.runtime.supply.0.set(fixed);
        e.retry = 0;
        for _ in 0..4 {
            assert_eq!(e.tick(), Ok(500));
            assert_eq!(e.runtime.supply.online(), Ok(1));
        }
        assert!(e.runtime.hw(|h| h.buck && !h.ffc));
    }

    #[test]
    fn pps_feedback_error_quiesces_both_pumps_before_the_fixed_request() {
        let mut e = engine();
        e.auth.verified = true;
        assert_eq!(e.tick(), Ok(100));
        assert_eq!(e.tick(), Ok(100));
        assert_eq!(e.runtime.hw(|h| h.active), 3);
        e.runtime.fail_feedback.set(true);
        assert_eq!(e.tick(), Err(EIO));
        assert_eq!(e.runtime.hw(|h| h.active), 0);
        assert_eq!(e.runtime.supply.online(), Ok(1));
        assert_eq!(e.pps_state(), (false, false, false));
        assert!(e.pps_fault);
    }

    #[test]
    fn mismatched_idle_adc_never_starts_either_pump() {
        for master in [true, false] {
            let mut e = engine();
            e.auth.verified = true;
            assert_eq!(e.tick(), Ok(100));
            e.runtime.bad_idle_adc.set(Some(master));
            assert_eq!(e.tick(), Err(EIO));
            assert!(e.pps_fault);
            assert!(e
                .runtime
                .hw(|h| h.bus.pumps.borrow().iter().all(|&(_, on)| !on)));
            assert_eq!(e.runtime.supply.online(), Ok(1));
        }
    }

    #[test]
    fn failed_pump_enable_stays_on_fixed_power_until_a_new_session() {
        for master in [true, false] {
            let mut e = engine();
            e.auth.verified = true;
            let fixed = e.runtime.supply.0.get();
            assert_eq!(e.tick(), Ok(100));
            e.runtime.hw(|h| h.bus.reject_enable = Some(master));
            assert_eq!(e.tick(), Err(EIO));
            assert!(e.pps_fault && e.auth.verified);
            assert_eq!(e.runtime.hw(|h| h.active), 0);
            assert_eq!(e.runtime.supply.online(), Ok(1));
            // The actual PD stack restores the fixed PDO voltage on exit.
            e.runtime.supply.0.set(fixed);
            e.runtime.hw(|h| {
                h.bus.pumps.borrow_mut().clear();
                h.bus.reject_enable = None;
            });
            e.retry = 0;
            for _ in 0..8 {
                assert_eq!(e.transaction(Engine::tick), Ok(500));
            }
            assert!(e.runtime.hw(|h| h.buck && !h.ffc));
            assert!(e
                .runtime
                .hw(|h| h.bus.pumps.borrow().iter().all(|&(_, on)| !on)));
            e.runtime.epoch.set(2);
            e.transaction(|_| Ok(())).unwrap();
            assert!(!e.pps_fault);
        }
    }

    #[test]
    fn pump_failure_blocks_contract_change_and_retries_revoke() {
        let mut e = engine();
        e.runtime.supply.set(Property::Online, 2).unwrap();
        e.runtime.hw(|h| h.bus.fail_master = true);
        assert_eq!(e.revoke(), Err(EIO));
        assert!(e.auth.revoking && !e.runtime.revoked.get());
        assert_eq!(e.runtime.supply.online(), Ok(2));
        e.runtime.hw(|h| h.bus.fail_master = false);
        e.revoke().unwrap();
        assert!(e.runtime.revoked.get());
        assert_eq!(e.runtime.supply.online(), Ok(1));
    }

    #[test]
    fn suspend_drains_before_bus_gate_and_balances_fault_mask() {
        #[derive(Default)]
        struct Client {
            depth: Cell<u8>,
            blocked: Cell<bool>,
            polls: Cell<u32>,
            masks: Cell<u32>,
        }
        impl ClientPower for Client {
            fn irq_enabled(&self, on: bool) {
                assert!(!self.blocked.get());
                self.depth.set(if on {
                    self.depth.get() - 1
                } else {
                    self.depth.get() + 1
                });
                self.masks.set(self.masks.get() + 1);
            }
            fn block_bus(&self, on: bool) {
                assert_ne!(self.blocked.replace(on), on)
            }
            fn poll_now(&self) {
                assert!(!self.blocked.get());
                self.polls.set(self.polls.get() + 1)
            }
        }
        for initial in [0, 1] {
            let c = Client::default();
            c.depth.set(initial);
            suspend(&c, PMU);
            assert!(c.blocked.get());
            assert_eq!(c.depth.get(), initial + 1);
            assert_eq!(c.polls.get(), 0);
            resume(&c, PMU);
            assert_eq!(c.depth.get(), initial);
            assert_eq!(c.polls.get(), 1);
            assert_eq!(c.masks.get(), 2);
        }
        let xm = Client::default();
        suspend(&xm, XM);
        assert!(xm.blocked.get());
        resume(&xm, XM);
        assert_eq!(xm.masks.get(), 0);
        assert_eq!(xm.polls.get(), 1);
    }
}
