// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 26G26G CPU/CCI clocks, shared supplies and PMIF software channel 2.
#![forbid(unsafe_code)]

use crate::hw_traits::{Delay, HwError, HwResult, Mmio, Regmap};
use core::ops::RangeInclusive;

#[path = "cpufreq/curve.rs"]
mod curve;
#[path = "cpufreq/energy.rs"]
pub mod energy;
pub use curve::{nominal_selector, thermal_trim, Sustained, MAX_TRIM};

/// Keep the CPU idle exit latency at zero during the first boot service
/// bursts. A late bind or rebind must not start another full window.
pub fn boot_latency_ms(boottime_ns: u64) -> u32 {
    75_000u64.saturating_sub(boottime_ns / 1_000_000) as u32
}

/// One calibrated operating point. Selectors are absolute units of 6.25 mV.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Opp {
    /// Frequency reported to Linux.
    pub khz: u32,
    /// Minimum MT6315 selector for this point.
    pub selector: u8,
}

const fn opp(mhz: u32, selector: u8) -> Opp {
    Opp {
        khz: mhz * 1000,
        selector,
    }
}

/// A55 (CPUs 0..3), ascending in CPUFreq order.
#[rustfmt::skip]
pub const LITTLE: [Opp; 16] = [
    opp(500, 89), opp(600, 90), opp(675, 92), opp(750, 94),
    opp(850, 97), opp(925, 99), opp(1000, 101), opp(1075, 103),
    opp(1250, 107), opp(1350, 110), opp(1450, 112), opp(1525, 114),
    opp(1625, 117), opp(1725, 122), opp(1800, 124), opp(2000, 132),
];

/// A78 BL1..3 (CPUs 4..6).
#[rustfmt::skip]
pub const BIG: [Opp; 16] = [
    opp(437, 90), opp(700, 90), opp(902, 94), opp(1046, 97),
    opp(1162, 99), opp(1335, 103), opp(1451, 105), opp(1537, 107),
    opp(1624, 108), opp(1740, 110), opp(1855, 115), opp(1985, 120),
    opp(2200, 128), opp(2354, 134), opp(2507, 140), opp(2600, 142),
];

/// A78 BL0 (CPU 7). Chopin's measured 26G26G bin tops out at 887.5 mV.
#[rustfmt::skip]
pub const PRIME: [Opp; 16] = [
    opp(659, 90), opp(921, 95), opp(1108, 98), opp(1258, 101),
    opp(1370, 103), opp(1482, 105), opp(1632, 107), opp(1745, 109),
    opp(1820, 110), opp(1938, 115), opp(2032, 120), opp(2127, 124),
    opp(2292, 131), opp(2410, 136), opp(2529, 141), opp(2600, 142),
];

/// DSU interconnect, descending in firmware order.
#[rustfmt::skip]
pub const CCI: [Opp; 16] = [
    opp(1700, 136), opp(1540, 133), opp(1400, 131), opp(1322, 126),
    opp(1288, 122), opp(1255, 119), opp(1182, 114), opp(1092, 111),
    opp(1021, 109), opp(949, 106), opp(895, 104), opp(824, 101),
    opp(770, 99), opp(716, 97), opp(627, 94), opp(520, 89),
];

/// Stock CCI_26G26G[normal/perf][LITTLE][min(BIG, PRIME)], fastest index 0.
#[rustfmt::skip]
pub const CCI_MAP: [[[u8; 16]; 16]; 2] = [
    [
        [4, 5, 6, 6, 7, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 10, 10, 10, 10, 10, 10, 10],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 10, 10, 10, 10, 10, 10, 10],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 11, 11, 11, 11, 11, 11],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 12, 12, 12, 12, 12, 12],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 13, 13, 13, 13, 13, 13],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 13, 13, 13, 13, 13, 13],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 13, 13, 14, 14, 14, 14],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 13, 13, 14, 15, 15, 15],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 13, 13, 14, 15, 15, 15],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 13, 13, 14, 15, 15, 15],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 13, 13, 14, 15, 15, 15],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 13, 13, 14, 15, 15, 15],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 13, 13, 14, 15, 15, 15],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 13, 13, 14, 15, 15, 15],
        [4, 5, 6, 6, 7, 8, 9, 10, 10, 11, 13, 13, 14, 15, 15, 15],
    ],
    [
        [0, 0, 0, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 5, 5, 5, 5, 5, 5, 5],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 6, 6, 6, 6, 6, 6],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 6, 6, 6, 6, 6, 6],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 7, 7, 7, 7, 7, 7],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 8, 8, 8, 8, 8, 8],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 8, 9, 9, 9, 9, 9],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 8, 9, 10, 10, 10, 10],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 8, 9, 10, 12, 12, 12],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 8, 9, 10, 12, 13, 13],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 8, 9, 10, 12, 14, 14],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 8, 9, 10, 12, 14, 14],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 8, 9, 10, 12, 14, 15],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 8, 9, 10, 12, 14, 15],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 8, 9, 10, 12, 14, 15],
        [0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 8, 9, 10, 12, 14, 15],
    ],
];

/// The three independent CPU policies, indexed as in the thermal bus ABI.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Cluster {
    /// CPUs 0..3.
    Little,
    /// CPUs 4..6.
    Big,
    /// CPU 7.
    Prime,
}

impl Cluster {
    /// Policy containing the given logical CPU.
    pub fn for_cpu(cpu: u32) -> HwResult<Self> {
        match cpu {
            0..=3 => Ok(Self::Little),
            4..=6 => Ok(Self::Big),
            7 => Ok(Self::Prime),
            _ => Err(HwError::Invalid),
        }
    }

    /// First logical CPU of the policy.
    pub fn first_cpu(self) -> u32 {
        [0, 4, 7][self as usize]
    }

    /// Match Linux's boot-time upward rounding before publishing a policy.
    pub fn initial_index(self, rate: u32) -> HwResult<Option<usize>> {
        if rate == 0 {
            return Err(HwError::Io);
        }
        match self.table().binary_search_by_key(&rate, |o| o.khz) {
            Ok(_) => Ok(None),
            Err(index) => Ok(Some(index.min(15))),
        }
    }

    /// CPUFreq table in ascending order.
    pub const fn table(self) -> &'static [Opp; 16] {
        match self {
            Self::Little => &LITTLE,
            Self::Big => &BIG,
            Self::Prime => &PRIME,
        }
    }
}

/// Calibrated dynamic plus leakage power per core in microwatts, 26G26G.
const POWER: [[u32; 16]; 3] = [
    [
        38118, 41115, 45692, 50570, 57661, 63434, 69547, 76025, 91716, 101501, 111894, 119982,
        130858, 142301, 151083, 176025,
    ],
    [
        176400, 209990, 265306, 310890, 349773, 414552, 461900, 499543, 531145, 584487, 640352,
        702523, 827591, 926731, 1034856, 1103326,
    ],
    [
        284261, 368462, 437677, 497082, 553728, 613920, 698367, 766101, 817578, 893088, 967666,
        1031591, 1169171, 1275056, 1388531, 1469964,
    ],
];

impl Cluster {
    /// EM asks for the first frequency at or above a kHz lower bound.
    pub fn active_power(self, lower: usize) -> HwResult<(u32, u32)> {
        self.table()
            .iter()
            .zip(POWER[self as usize].iter())
            .find(|(opp, _)| opp.khz as usize >= lower)
            .map(|(opp, &power)| (opp.khz, power))
            .ok_or(HwError::Invalid)
    }

    /// Check each operating point, including the scaled power/frequency
    /// ratio. Linux computes final cost with its own capacity normalization.
    pub fn valid_energy(self) -> bool {
        let mut last = (0, 0);
        let peak = u64::from(self.table()[15].khz);
        for (opp, &power) in self.table().iter().zip(&POWER[self as usize]) {
            if opp.khz <= last.0 || power <= last.1 {
                return false;
            }
            let cost = u64::from(power) * peak / u64::from(opp.khz);
            if !(1..=u64::from(u32::MAX)).contains(&cost) {
                return false;
            }
            last = (opp.khz, power);
        }
        true
    }
}

/// PPM limits are independent of external freq_qos and thermal votes.
#[derive(Clone, Copy)]
struct Ppm {
    min: i32,
    max: i32,
}
impl Ppm {
    fn limits(self, c: Cluster, min: u32, max: u32, thermal: u32) -> (u32, u32) {
        let table = c.table();
        let ceiling = if self.max > 0 {
            self.max as u32
        } else {
            u32::MAX
        };
        let high = max.min(thermal).min(ceiling);
        let high = table
            .iter()
            .rev()
            .find(|o| o.khz <= high)
            .unwrap_or(&table[0])
            .khz;
        let low = min.max(self.min.max(0) as u32).min(high);
        (low, high)
    }
}

/// Delta sampler for cumulative NOHZ wall and idle counters in microseconds.
#[derive(Default, Clone, Copy)]
pub struct IdleSample {
    wall: u64,
    idle: u64,
}
impl IdleSample {
    /// Busy percent from the previous short NOHZ interval. Exclude resets,
    /// hotplug, and long gaps between bursts (including a suspend).
    pub fn busy_percent(&self, wall: u64, idle: u64) -> Option<u16> {
        let elapsed = wall.checked_sub(self.wall)?;
        let slept = idle.checked_sub(self.idle)?;
        if self.wall == 0 || !(200_000..=600_000).contains(&elapsed) {
            return None;
        }
        (elapsed.saturating_sub(slept) * 100)
            .checked_div(elapsed)
            .map(|pct| pct as u16)
    }

    /// Require at least 99% idle over 200 ms or more, allowing brief IRQ work.
    pub fn update(&mut self, wall: u64, idle: u64, available: bool) -> bool {
        let quiet = available && self.wall != 0 && wall > self.wall && idle >= self.idle && {
            let elapsed = wall - self.wall;
            let busy = elapsed.saturating_sub(idle - self.idle);
            elapsed >= 200_000 && busy <= elapsed / 100
        };
        *self = Self { wall, idle };
        quiet
    }
}

/// A floor OPP is a valid point in the busy-time history while the other
/// A78 policy is active. It cannot establish an above-floor NOHZ interval.
#[derive(Clone, Copy, Default)]
pub struct A78Sample {
    counters: IdleSample,
    above_floor: bool,
}

impl A78Sample {
    /// Return the busy percentage and whether the policy may drain a stale
    /// schedutil vote. The first interval after a floor only contributes load.
    pub fn observe(
        &mut self,
        wall: u64,
        idle: u64,
        above_floor: bool,
        available: bool,
    ) -> (u16, bool) {
        let busy = self.counters.busy_percent(wall, idle).unwrap_or(0);
        let quiet = self
            .counters
            .update(wall, idle, above_floor && self.above_floor && available);
        self.above_floor = above_floor;
        (busy, quiet)
    }

    /// A successful idle QoS update can reach the floor after sampling.
    pub fn at_floor(&mut self) {
        self.above_floor = false;
    }
}

/// Clamp to the greatest permitted OPP, saturating at the hardware floor.
pub fn clamp_opp_index(cluster: Cluster, requested_idx: usize, cap_khz: u32) -> usize {
    let limit = cluster
        .table()
        .iter()
        .rposition(|o| o.khz <= cap_khz)
        .unwrap_or(0);
    requested_idx.min(limit)
}

// Both probe and transition convert Linux indices to firmware order (0 fastest).
fn cci_opp([little, big, prime]: [usize; 3], perf: bool) -> HwResult<Opp> {
    if little >= 16 || big >= 16 || prime >= 16 {
        return Err(HwError::Invalid);
    }
    // Firmware uses LITTLE rows and A78 columns, fastest index first.
    let index = CCI_MAP[perf as usize][little][big.min(prime)];
    CCI.get(index as usize).copied().ok_or(HwError::Invalid)
}

// APMIXEDSYS CON1 / MCUCFG CKDIV1. BL0 is CPU7, after BL1..3 in MCUCFG.
const DOMAINS: [(usize, usize); 6] = [
    (0x20c, 0x2a0),
    (0x22c, 0x2a4),
    (0x23c, 0x2a8),
    (0x24c, 0x2ac),
    (0x21c, 0x2b0),
    (0x25c, 0x2e0),
];
const PCW: u32 = (1 << 22) - 1;
const POST: u32 = 7 << 24;
const TOGGLE: u32 = 1 << 31;
const SRC: u32 = 3 << 9;
const ARMPLL: u32 = 1 << 9;
const DIV: u32 = 31 << 17;
const CCI_DOMAIN: usize = 5;
const BOOT_LITTLE: u32 = 1_791_000;
const BOOT_CCI: u32 = 800_000;

/// Encode CON1's post-divider and fractional PCW, excluding the change strobe.
pub fn encode_pcw(domain: usize, khz: u32) -> HwResult<u32> {
    if domain >= DOMAINS.len() || !(1..=3_000_000).contains(&khz) {
        return Err(HwError::Invalid);
    }
    let threshold = if (1..=4).contains(&domain) {
        1_624_000
    } else {
        1_625_000
    };
    let post = if khz >= threshold {
        0
    } else if khz < 750_000 || (domain == CCI_DOMAIN && khz == BOOT_CCI) {
        2
    } else {
        1
    };
    Ok((post << 24) | (((u64::from(khz) << (14 + post)) / 26_000) as u32))
}

fn decode_rate(con1: u32, mux: u32) -> HwResult<u32> {
    let post = (con1 & POST) >> 24;
    // CLK_SRC is transient during PSCI idle. Only the fixed /1 divider and
    // configured PLL determine the policy rate. Stock OPPs are whole MHz.
    if post > 4 || mux & DIV != 8 << 17 {
        return Err(HwError::Io);
    }
    let khz = ((u64::from(con1 & PCW) * 26_000) >> (14 + post)) as u32;
    let rounded = (khz + 500) / 1000 * 1000;
    if rounded == 0 {
        Err(HwError::Io)
    } else {
        Ok(rounded)
    }
}

/// Shared with CPU_PM_EXIT. Only PLL/MMIO and short busy delays may run inside.
pub trait MuxLock {
    /// Exclude all other mux accesses with local interrupts disabled.
    fn with<T>(&self, op: impl FnOnce() -> T) -> T;
}

/// Six PLLs and their glitch-free MCUCFG clock source selectors.
pub struct PllBank<M, D, L> {
    regs: PllRegs<M, D>,
    lock: L,
}

struct PllRegs<M, D> {
    pll: M,
    mux: M,
    delay: D,
}

impl<M: Mmio, D: Delay> PllRegs<M, D> {
    fn rate(&mut self, (con1, div): (usize, usize)) -> HwResult<u32> {
        decode_rate(self.pll.read32(con1)?, self.mux.read32(div)?)
    }

    fn restore(&mut self, (con1, div): (usize, usize)) -> HwResult {
        if self
            .pll
            .read32(con1.checked_sub(4).ok_or(HwError::Invalid)?)?
            & 1
            != 0
        {
            let value = self.mux.read32(div)?;
            if value & SRC != ARMPLL {
                self.mux.write32(div, (value & !SRC) | ARMPLL)?;
            }
        }
        Ok(())
    }

    fn park(&mut self, div: usize) -> HwResult {
        for _ in 0..16 {
            let value = self.mux.read32(div)?;
            if value & SRC == 0 {
                return Ok(());
            }
            self.mux.write32(div, value & !SRC)?;
            if self.mux.read32(div)? & SRC == 0 {
                return Ok(());
            }
            self.delay.delay_us(1);
        }
        Err(HwError::Again)
    }

    fn program(&mut self, group: &[(usize, usize)], words: &[u32; 3]) -> HwResult {
        for (&(con1, _), &word) in group.iter().zip(words) {
            self.pll.write32(con1, word & !TOGGLE)?;
            self.pll.write32(con1, word | TOGGLE)?;
        }
        self.delay.delay_us(20);
        for (&(con1, _), &word) in group.iter().zip(words) {
            if (self.pll.read32(con1)? ^ word) & (PCW | POST) != 0 {
                return Err(HwError::Io);
            }
        }
        Ok(())
    }

    fn change(&mut self, group: &[(usize, usize)], khz: u32, bits: u32) -> HwResult {
        let mut saved = [0; 3];
        let mut old = None;
        for (&(con1, div), word) in group.iter().zip(&mut saved) {
            *word = self.pll.read32(con1)?;
            let rate = decode_rate(*word, self.mux.read32(div)?)?;
            if old.replace(rate).is_some_and(|prev| prev != rate) {
                return Err(HwError::Io);
            }
        }
        if old == Some(khz) {
            return Ok(());
        }
        let next = saved.map(|word| (word & !(PCW | POST | TOGGLE)) | bits);
        let result = (|| {
            for &(_, div) in group {
                self.park(div)?;
            }
            // A wake may have contended on an earlier sibling while parking.
            for &(_, div) in group {
                if self.mux.read32(div)? & SRC != 0 {
                    return Err(HwError::Again);
                }
            }
            if let Err(err) = self.program(group, &next) {
                self.program(group, &saved).map_err(|_| HwError::Io)?;
                return Err(err);
            }
            Ok(())
        })();
        // Restore every enabled member, even after a partial park or rollback.
        let mut restored = Ok(());
        for &domain in group {
            restored = restored.and(self.restore(domain));
        }
        restored?;
        result?;
        for &domain in group {
            if self.rate(domain)? != khz {
                return Err(HwError::Io);
            }
        }
        Ok(())
    }
}

impl<M: Mmio, D: Delay, L: MuxLock> PllBank<M, D, L> {
    /// Bind the PLL and MCUCFG windows to their common lock.
    pub fn new(pll: M, mux: M, delay: D, lock: L) -> Self {
        Self {
            regs: PllRegs { pll, mux, delay },
            lock,
        }
    }

    /// Configured policy rate, including when parked on the 26 MHz source.
    pub fn rate_khz(&mut self, domain: usize) -> HwResult<u32> {
        let &regs = DOMAINS.get(domain).ok_or(HwError::Invalid)?;
        self.lock.with(|| self.regs.rate(regs))
    }

    // Snapshot every clock sharing a rail about to fall in one short
    // synchronized read. Never hold the IRQ lock across PMIF or PWRAP.
    fn check_users(
        &mut self,
        [ll, big, prime]: [u32; 3],
        sp: bool,
        pp: bool,
        cci: Option<u32>,
    ) -> HwResult {
        self.lock.with(|| {
            if sp && self.regs.rate(DOMAINS[0])? != ll {
                return Err(HwError::Io);
            }
            if pp {
                for domain in &DOMAINS[1..=3] {
                    if self.regs.rate(*domain)? != big {
                        return Err(HwError::Io);
                    }
                }
                if self.regs.rate(DOMAINS[4])? != prime {
                    return Err(HwError::Io);
                }
            }
            if let Some(khz) = cci {
                if self.regs.rate(DOMAINS[CCI_DOMAIN])? != khz {
                    return Err(HwError::Io);
                }
            }
            Ok(())
        })
    }

    /// Restore the waking CPU's PLL and the shared CCI after MCU system off.
    pub fn restore_cpu_mux(&mut self, cpu: u32) -> HwResult {
        if cpu >= 8 {
            return Ok(());
        }
        let domain = DOMAINS[cpu.saturating_sub(3) as usize];
        self.lock.with(|| {
            let cpu = self.regs.restore(domain);
            cpu.and(self.regs.restore(DOMAINS[CCI_DOMAIN]))
        })
    }

    fn tune(&mut self, range: RangeInclusive<usize>, khz: u32) -> HwResult {
        let bits = encode_pcw(*range.start(), khz)?;
        let group = DOMAINS.get(range).ok_or(HwError::Invalid)?;
        for attempt in 0..3 {
            match self.lock.with(|| self.regs.change(group, khz, bits)) {
                Err(HwError::Again) if attempt < 2 => self.regs.delay.delay_us(5),
                result => return result,
            }
        }
        Err(HwError::Again)
    }

    /// Change A55 or CCI to a calibrated or LK boot frequency.
    pub fn retune(&mut self, domain: usize, khz: u32) -> HwResult {
        let (table, boot) = match domain {
            0 => (&LITTLE, BOOT_LITTLE),
            CCI_DOMAIN => (&CCI, BOOT_CCI),
            _ => return Err(HwError::Invalid),
        };
        if khz != boot && !table.iter().any(|o| o.khz == khz) {
            return Err(HwError::Invalid);
        }
        self.tune(domain..=domain, khz)
    }

    /// Change the complete BL1..3 group or BL0, preserving sibling coherence.
    pub fn retune_a78(&mut self, range: RangeInclusive<usize>, khz: u32) -> HwResult {
        let table = match (*range.start(), *range.end()) {
            (1, 3) => &BIG,
            (4, 4) => &PRIME,
            _ => return Err(HwError::Invalid),
        };
        if khz != 730_000 && !table.iter().any(|o| o.khz == khz) {
            return Err(HwError::Invalid);
        }
        self.tune(range, khz)
    }
}

const ACC: usize = 0xc80;
const WDATA: usize = 0xc84;
const RDATA: usize = 0xc94;
const VLD_CLR: usize = 0xca4;
const STA: usize = 0xca8;
const STATE: u32 = 7 << 1;
const WAIT_VLD_CLR: u32 = 6 << 1;
const S3: u8 = 3;
const PP: u8 = 6;
const SP: u8 = 7;
const ELR0: u16 = 0x1449;
const ELR4: u16 = 0x144d;
const VBUCK1_DBG0: u16 = 0x1499;
const VBUCK1_DBG4: u16 = 0x149d;
const VBUCK3_DBG0: u16 = 0x1599;
const VBUCK3_DBG4: u16 = 0x159d;

/// SWINF_2 on the boot-configured PMIF. All clients share a sleepable lock.
pub struct PmifBus<M, D> {
    io: M,
    delay: D,
    read_outstanding: bool,
}

impl<M: Mmio, D: Delay> PmifBus<M, D> {
    /// Use the bootloader configuration without resetting the interface.
    pub fn new(io: M, delay: D) -> Self {
        Self {
            io,
            delay,
            read_outstanding: false,
        }
    }

    fn wait(&mut self, state: u32, us: u32) -> HwResult {
        self.io
            .poll_until(STA, STATE, state, 1, us + 1, &mut self.delay)
            .map(|_| ())
    }

    fn command(&mut self, sid: u8, reg: u16) -> HwResult<u32> {
        if !matches!(sid, S3 | PP | SP) {
            return Err(HwError::Invalid);
        }
        match self.wait(0, 50) {
            Err(HwError::Timeout) => {
                // Only acknowledge a late result from our own failed read.
                // Discard it, then require the caller to retry from idle.
                if self.read_outstanding && self.io.read32(STA)? & STATE == WAIT_VLD_CLR {
                    self.io.write32(VLD_CLR, 1)?;
                    self.read_outstanding = false;
                }
                return Err(HwError::Busy);
            }
            result => result?,
        }
        self.read_outstanding = false;
        Ok((3 << 30) | (u32::from(sid) << 24) | u32::from(reg))
    }

    /// Read one byte and acknowledge the result before releasing the channel.
    pub fn read(&mut self, sid: u8, reg: u16) -> HwResult<u8> {
        let command = self.command(sid, reg)?;
        self.io.write32(ACC, command)?;
        self.read_outstanding = true;
        self.wait(WAIT_VLD_CLR, 1000)?;
        let data = self.io.read32(RDATA);
        self.io.write32(VLD_CLR, 1)?;
        self.read_outstanding = false;
        self.wait(0, 1000)?;
        Ok(data? as u8)
    }

    /// Allow the write request to leave idle before testing for completion.
    pub fn write(&mut self, sid: u8, reg: u16, value: u8) -> HwResult {
        let command = self.command(sid, reg)?;
        self.io.write32(WDATA, u32::from(value))?;
        self.io.write32(ACC, command | (1 << 29))?;
        self.delay.delay_us(2);
        self.wait(0, 1000)
    }
}

/// All MT6315 selectors are in 6250 µV steps.
pub const UV_STEP: u32 = 6250;
const SRAM_ZERO: u8 = 80;
const CPU_MIN: u8 = 88;
const CPU_CEILING: u8 = 142;
const SRAM_MARGIN: u8 = 16;
const SRAM_FLOOR: u8 = 120;
const MAX_MOVE: u8 = 8;
const HANDOFF: u8 = 160;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct Rails {
    cpu: u8,
    sram: u8,
}

fn target_sram(cpu: u8) -> u8 {
    cpu.saturating_add(SRAM_MARGIN).max(SRAM_FLOOR)
}

#[derive(Clone, Copy)]
struct Supply {
    sid: u8,
    elr: u16,
    monitor: u16,
    enable: u16,
    sram_elr: u32,
    sram_monitor: u32,
}

// MT6359P VSRAM_PROC1 and VSRAM_PROC2 (vsram_others) have separate DA monitors.
const A78: Supply = Supply {
    sid: PP,
    elr: ELR0,
    monitor: VBUCK1_DBG0,
    enable: VBUCK1_DBG4,
    sram_elr: 0x1b44,
    sram_monitor: 0x1e90,
};
const A55_CCI: Supply = Supply {
    sid: SP,
    elr: ELR4,
    monitor: VBUCK3_DBG0,
    enable: VBUCK3_DBG4,
    sram_elr: 0x1b46,
    sram_monitor: 0x1eb0,
};

impl Supply {
    fn valid(self, r: Rails, boot: bool) -> bool {
        if self.sid == SP && boot && r.cpu > CPU_CEILING {
            return r.cpu <= HANDOFF && r.sram == HANDOFF;
        }
        (CPU_MIN..=CPU_CEILING).contains(&r.cpu)
            && r.sram >= target_sram(r.cpu)
            && r.sram <= r.cpu + 40
            && r.sram
                <= if self.sid == SP {
                    HANDOFF
                } else {
                    CPU_CEILING + SRAM_MARGIN
                }
    }

    fn feedback(
        self,
        bus: &mut PmifBus<impl Mmio, impl Delay>,
        map: &mut impl Regmap,
        boot: bool,
    ) -> HwResult<Rails> {
        for attempt in 0..=20 {
            if attempt != 0 {
                bus.delay.delay_us(10);
            }
            let sel = bus.read(self.sid, self.elr)?;
            let cpu = bus.read(self.sid, self.monitor)?;
            if bus.read(self.sid, self.enable)? & 1 == 0 {
                return Err(HwError::Range);
            }
            let sram_sel = map.read(self.sram_elr)? & 0x7f;
            let mon = (map.read(self.sram_monitor)? >> 8) & 0x7f;
            if sel == cpu && sram_sel == mon {
                let r = Rails {
                    cpu,
                    sram: mon as u8 + SRAM_ZERO,
                };
                return self.valid(r, boot).then_some(r).ok_or(HwError::Range);
            }
        }
        Err(HwError::Range)
    }
}

/// A coupled MT6315 CPU buck and MT6359P SRAM LDO. A pending step is
/// rechecked after PMIF contention before any further clock or rail change.
pub struct RailPair {
    supply: Supply,
    live: Rails,
    pending: Option<Rails>,
    // A timed-out transaction may have committed. Only an explicit
    // recovery may accept the second endpoint, never an arbitrary voltage.
    alternate: Option<Rails>,
}

impl RailPair {
    fn probe(
        supply: Supply,
        bus: &mut PmifBus<impl Mmio, impl Delay>,
        map: &mut impl Regmap,
        boot: bool,
    ) -> HwResult<Self> {
        Ok(Self {
            supply,
            live: supply.feedback(bus, map, boot)?,
            pending: None,
            alternate: None,
        })
    }

    fn needs_feedback(&self, cpu: u8) -> bool {
        self.pending.is_some() || self.live.cpu != cpu || self.live.sram != target_sram(cpu)
    }

    fn confirm(
        &mut self,
        bus: &mut PmifBus<impl Mmio, impl Delay>,
        map: &mut impl Regmap,
        boot: bool,
    ) -> HwResult {
        // A failed preflight read invalidates cached feedback just like an
        // unconfirmed write. Even a same-voltage request must retry it.
        let expected = *self.pending.get_or_insert(self.live);
        let actual = self.supply.feedback(bus, map, boot)?;
        if actual != expected {
            return Err(HwError::Range);
        }
        self.live = actual;
        self.pending = None;
        self.alternate = None;
        Ok(())
    }

    fn resolve(
        &mut self,
        bus: &mut PmifBus<impl Mmio, impl Delay>,
        map: &mut impl Regmap,
    ) -> HwResult {
        let Some(expected) = self.pending else {
            return Ok(());
        };
        let actual = self.supply.feedback(bus, map, false)?;
        if actual != expected && Some(actual) != self.alternate {
            return Err(HwError::Range);
        }
        self.pending = Some(actual);
        self.alternate = None;
        // Independently reconfirm the selected endpoint before continuing.
        self.confirm(bus, map, false)
    }

    fn next(&self, target: u8, boot: bool) -> HwResult<Rails> {
        let mut next = self.live;
        let Rails { cpu, sram } = next;
        let restore = boot && self.supply.sid == SP && target == HANDOFF;
        if !self.supply.valid(next, boot)
            || (!restore && !(CPU_MIN..=CPU_CEILING).contains(&target))
        {
            return Err(HwError::Range);
        }
        // LK's equal 1 V selectors are only valid at the original boot rates.
        // Keep SRAM at 1 V until the CPU has crossed the runtime ceiling.
        if restore && cpu >= CPU_CEILING {
            if sram < HANDOFF {
                next.sram = HANDOFF;
            } else {
                next.cpu = cpu
                    .saturating_add(1)
                    .checked_next_multiple_of(MAX_MOVE)
                    .ok_or(HwError::Range)?
                    .min(HANDOFF);
            }
        } else if cpu > CPU_CEILING {
            next.cpu = (cpu - MAX_MOVE).max(CPU_CEILING);
        } else if cpu < target {
            let step = (cpu + MAX_MOVE).min(target).min(CPU_CEILING);
            if sram < target_sram(step) {
                // Cross the SRAM floor with a full bounded step when the
                // final vote requires it. No extra partial write at 750 mV.
                next.sram = if boot {
                    target_sram(step)
                } else {
                    // Use the smallest first rise leaving only full steps
                    // to the final SRAM vote, never below the next CPU step.
                    let end = target_sram(target);
                    let remaining = end.saturating_sub(sram).saturating_sub(1) / MAX_MOVE;
                    target_sram(step).max(end.saturating_sub(remaining * MAX_MOVE))
                };
            } else {
                next.cpu = step;
            }
        } else if sram > target_sram(cpu) {
            next.sram = (sram - MAX_MOVE).max(target_sram(cpu));
        } else if cpu > target {
            next.cpu = (cpu - MAX_MOVE).max(target);
        }
        if !self.supply.valid(next, boot)
            || cpu.abs_diff(next.cpu) > MAX_MOVE
            || sram.abs_diff(next.sram) > MAX_MOVE
        {
            return Err(HwError::Range);
        }
        Ok(next)
    }

    // Initial feedback has already been confirmed by the caller under the
    // same lock. Each step changes exactly one selector and verifies both.
    fn move_to(
        &mut self,
        bus: &mut PmifBus<impl Mmio, impl Delay>,
        map: &mut impl Regmap,
        target: u8,
        boot: bool,
    ) -> HwResult {
        for _ in 0..20 {
            let next = self.next(target, boot)?;
            if next == self.live {
                return Ok(());
            }
            // A transfer can fail after the PMIC accepted it. Until command
            // completion is known, require fresh feedback matching the old
            // pair before another request may trust the cached selectors.
            self.pending = Some(self.live);
            self.alternate = Some(next);
            if next.sram != self.live.sram {
                map.update_bits(
                    self.supply.sram_elr,
                    0x7f,
                    u32::from(next.sram.checked_sub(SRAM_ZERO).ok_or(HwError::Range)?),
                )?;
            } else {
                bus.write(self.supply.sid, self.supply.elr, next.cpu)?;
            }
            self.pending = Some(next);
            self.alternate = None;
            // MT6893 VPROC/VSRAM: allow the slower documented 10 mV/us
            // upward slew, plus 5 us command latency and 2 us margin.
            // Keep the original full delay on handoff and all falls.
            let rise = next
                .cpu
                .saturating_sub(self.live.cpu)
                .max(next.sram.saturating_sub(self.live.sram));
            let wait = if boot || rise == 0 {
                15
            } else {
                7 + (u32::from(rise) * UV_STEP).div_ceil(10_000)
            };
            bus.delay.delay_us(wait);
            self.confirm(bus, map, boot)?;
        }
        Err(HwError::Timeout)
    }
}

const BUCK_TOP_CON0: u16 = 0x1440;
const BUCK_TOP_CON0_SET: u16 = 0x1441;
const BUCK_TOP_CON0_CLR: u16 = 0x1442;

/// SP VBUCK1 (MFG). Only bit zero of BUCK_TOP_CON0 belongs to the GPU.
pub struct VgpuRail;

impl VgpuRail {
    /// A requested enable is not proof of power. A disagreement also
    /// prevents dropping SRAM beneath a potentially starting GPU buck.
    pub fn enabled(bus: &mut PmifBus<impl Mmio, impl Delay>) -> HwResult<bool> {
        let requested = bus.read(SP, BUCK_TOP_CON0)? & 1;
        let actual = bus.read(SP, VBUCK1_DBG4)? & 1;
        if requested != actual {
            return Err(HwError::Again);
        }
        Ok(actual != 0)
    }

    fn live(bus: &mut PmifBus<impl Mmio, impl Delay>) -> HwResult<bool> {
        if bus.read(SP, VBUCK1_DBG4)? & 1 != 0 {
            return Ok(true);
        }
        // Only a confirmed off state permits substituting ELR for DA.
        if bus.read(SP, BUCK_TOP_CON0)? & 1 != 0 {
            return Err(HwError::Again);
        }
        Ok(false)
    }

    /// W1S/W1C may have committed even when PMIF lost the completion.
    /// Report success only after both the request and physical enable
    /// agree. This also makes a second disable safe with a retained vote.
    pub fn switch(bus: &mut PmifBus<impl Mmio, impl Delay>, on: bool) -> HwResult {
        let write = bus.write(
            SP,
            if on {
                BUCK_TOP_CON0_SET
            } else {
                BUCK_TOP_CON0_CLR
            },
            1,
        );
        for _ in 0..20 {
            bus.delay.delay_us(65);
            match Self::enabled(bus) {
                Ok(actual) if actual == on => return Ok(()),
                Ok(_) if write.is_err() => return write,
                Ok(_) | Err(HwError::Again) => (),
                Err(e) => return Err(e),
            }
        }
        write.and(Err(HwError::Timeout))
    }

    /// Monitor live voltage while enabled; read the programmed target while off.
    pub fn get_sel(bus: &mut PmifBus<impl Mmio, impl Delay>) -> HwResult<u8> {
        let on = Self::live(bus)?;
        bus.read(SP, if on { VBUCK1_DBG0 } else { ELR0 })
    }

    /// Program only the board's 550..750 mV range. MT6893 gpufreq uses
    /// 12.5 mV/us rising and 5 mV/us falling plus 9 us. Round up and
    /// confirm actual DA feedback before releasing the shared PMIF lock.
    pub fn set_sel(bus: &mut PmifBus<impl Mmio, impl Delay>, sel: u32) -> HwResult {
        let uv = Self::voltage(sel)?;
        let live = Self::live(bus)?;
        let settle = if live {
            match Self::voltage(u32::from(bus.read(SP, VBUCK1_DBG0)?)) {
                Ok(prev) => {
                    let delta = uv.abs_diff(prev);
                    9 + if uv > prev {
                        delta.div_ceil(12_500)
                    } else {
                        delta.div_ceil(5_000)
                    }
                }
                // Unknown LK selector: allow a return to the approved range.
                Err(_) => 140,
            }
        } else {
            // No valid starting point before enable. Preserve the full wait
            // and check the programmed ELR, never substitute it for live DA.
            140
        };
        bus.write(SP, ELR0, sel as u8)?;
        bus.delay.delay_us(settle);
        if !live {
            return if u32::from(Self::get_sel(bus)?) == sel {
                Ok(())
            } else {
                Err(HwError::Io)
            };
        }
        let mut left = 140u32.saturating_sub(settle);
        loop {
            if bus.read(SP, VBUCK1_DBG4)? & 1 == 0 {
                return Err(HwError::Io);
            }
            if u32::from(bus.read(SP, VBUCK1_DBG0)?) == sel {
                return Ok(());
            }
            if left == 0 {
                return Err(HwError::Io);
            }
            let delay = left.min(10);
            bus.delay.delay_us(delay);
            left -= delay;
        }
    }

    /// Confirm VGPU and VSRAM_OTHERS at their *actual* enabled voltages,
    /// independently of regulator-core's cached request and ELR readback.
    pub fn verify(
        bus: &mut PmifBus<impl Mmio, impl Delay>,
        map: &mut impl Regmap,
        vgpu_uv: u32,
        vsram_uv: u32,
    ) -> HwResult {
        let sel = vgpu_uv / UV_STEP;
        if vsram_uv != 750_000 || Self::voltage(sel)? != vgpu_uv {
            return Err(HwError::Invalid);
        }
        // MT6359P VSRAM_OTHERS_MON.DA_EN and VOSEL1.DA_VOSEL.
        let sram_sel = vsram_uv / UV_STEP - u32::from(SRAM_ZERO);
        if bus.read(SP, VBUCK1_DBG4)? & 1 == 0
            || u32::from(bus.read(SP, VBUCK1_DBG0)?) != sel
            || u32::from(bus.read(SP, ELR0)?) != sel
            || map.read(0x1f0c)? & 1 == 0
            || (map.read(0x1f10)? >> 8) & 0x7f != sram_sel
            || map.read(0x1b48)? & 0x7f != sram_sel
        {
            return Err(HwError::Range);
        }
        Ok(())
    }

    /// Map an absolute selector to microvolts.
    pub fn voltage(sel: u32) -> HwResult<u32> {
        if !(88..=120).contains(&sel) {
            return Err(HwError::Invalid);
        }
        Ok(sel * UV_STEP)
    }

    /// Smallest supported selector inside the inclusive voltage interval.
    pub fn selector(min_uv: i32, max_uv: i32) -> HwResult<u32> {
        if min_uv < 0 || max_uv < min_uv {
            return Err(HwError::Invalid);
        }
        let sel = (min_uv as u32).div_ceil(UV_STEP).max(88);
        if Self::voltage(sel)? > max_uv as u32 {
            return Err(HwError::Invalid);
        }
        Ok(sel)
    }
}

const VMD1: [(u16, u16); 3] = [(VBUCK1_DBG0, ELR0), (VBUCK3_DBG0, ELR4), (0x1619, 0x144f)];
const VRFDIG: u32 = 0x14ac;
const SPAR0: u32 = 0x05b8;

/// Immutable modem power defaults captured before exposing any callbacks.
pub struct ModemPower {
    vmd1: [u8; 3],
    vrfdig: u32,
}

impl ModemPower {
    /// Publish a snapshot only when all four reads succeed.
    pub fn snapshot(
        bus: &mut PmifBus<impl Mmio, impl Delay>,
        map: &mut impl Regmap,
    ) -> HwResult<Self> {
        let mut vmd1 = [0; 3];
        for (out, (monitor, _)) in vmd1.iter_mut().zip(VMD1) {
            *out = bus.read(S3, monitor)?;
        }
        Ok(Self {
            vmd1,
            vrfdig: map.read(VRFDIG)? & 0x7f,
        })
    }

    /// Attempt every nonzero rail and propagate the first failure.
    pub fn restore(
        &self,
        bus: &mut PmifBus<impl Mmio, impl Delay>,
        map: &mut impl Regmap,
    ) -> HwResult {
        let mut result = Ok(());
        for (sel, (_, reg)) in self.vmd1.into_iter().zip(VMD1) {
            if sel != 0 {
                result = result.and(bus.write(S3, reg, sel));
            }
        }
        if self.vrfdig != 0 {
            result = result.and(map.update_bits(VRFDIG, 0x7f, self.vrfdig));
        }
        result
    }

    /// The modem ABI assumes an external crystal if the RTC is unavailable.
    pub fn crystal_present(map: &mut impl Regmap) -> bool {
        map.read(SPAR0).unwrap_or(1 << 6) & (1 << 6) != 0
    }
}

/// Includes errno-preserving adapters, e.g. the MT6359P regmap.
pub fn transient(err: HwError) -> bool {
    matches!(err.to_errno(), -11 | -16)
}

fn retry<T>(mut operation: impl FnMut() -> HwResult<T>) -> HwResult<T> {
    for _ in 0..2 {
        match operation() {
            Err(err) if transient(err) => continue,
            result => return result,
        }
    }
    operation()
}

// Probe reads are idempotent. Keep the same PMIF instance until an
// outstanding read can be acknowledged, rather than orphan it on rebind.
fn snapshot<T>(mut read: impl FnMut() -> HwResult<T>) -> HwResult<T> {
    retry(|| match read() {
        Err(HwError::Timeout) => Err(HwError::Busy),
        other => other,
    })
}

/// All votes and live rails are protected by one sleepable lock. The IRQ lock
/// inside PllBank is released before any PMIF or regmap operation.
pub struct Dvfs<M, D, L, P, R> {
    clocks: PllBank<M, D, L>,
    /// Serialized with VGPU and the modem exports by the caller.
    pub bus: PmifBus<P, D>,
    /// MT6359P wrapper.
    pub pmic: R,
    /// Captured once during probe.
    pub modem: ModemPower,
    pp: RailPair,
    sp: RailPair,
    // Keep raw votes so a profile change always accounts for both A78s.
    pp_votes: [u8; 2],
    trim: u8,
    recover: bool,
    sustained: Sustained,
    current: [u32; 3],
    // Only DVFS changes the configured CCI rate. CPU_PM restores muxes only.
    // Invalidate before any change so failed transitions force a hardware read.
    settled_cci: Option<u32>,
    opp_idx: [usize; 3],
    cap: [u32; 3],
    ppm: [Ppm; 3],
    perf: bool,
    faulty: bool,
    /// Last attempted transition stage for error reporting.
    pub stage: &'static str,
    /// Failure releasing excess voltage after a committed CPU change.
    pub cleanup_error: Option<HwError>,
}

impl<M: Mmio, D: Delay, L: MuxLock, P: Mmio, R: Regmap> Dvfs<M, D, L, P, R> {
    /// Snapshot modem defaults, boot clocks and both physical rail pairs.
    pub fn probe(
        mut clocks: PllBank<M, D, L>,
        mut bus: PmifBus<P, D>,
        mut pmic: R,
    ) -> HwResult<Self> {
        let modem = snapshot(|| ModemPower::snapshot(&mut bus, &mut pmic))?;
        let current = [
            clocks.rate_khz(0)?,
            clocks.rate_khz(1)?,
            clocks.rate_khz(4)?,
        ];
        if clocks.rate_khz(2)? != current[1] || clocks.rate_khz(3)? != current[1] {
            return Err(HwError::Io);
        }
        let cci = clocks.rate_khz(CCI_DOMAIN)?;
        let boot = current[0] == BOOT_LITTLE && cci == BOOT_CCI;
        let pp = snapshot(|| RailPair::probe(A78, &mut bus, &mut pmic, false))?;
        let sp = snapshot(|| RailPair::probe(A55_CCI, &mut bus, &mut pmic, boot))?;
        // Round intermediate LK rates up for the first firmware CCI lookup.
        // Keep a full inherited PP vote until each A78 policy has changed.
        let clusters = [Cluster::Little, Cluster::Big, Cluster::Prime];
        let opp_idx = clusters.map(|c| {
            15 - c
                .table()
                .iter()
                .position(|o| o.khz >= current[c as usize])
                .unwrap_or(15)
        });
        Ok(Self {
            clocks,
            bus,
            pmic,
            modem,
            current,
            settled_cci: Some(cci),
            opp_idx,
            ppm: [Ppm { min: -1, max: -1 }; 3],
            perf: false,
            cap: clusters.map(|c| c.table()[15].khz),
            pp_votes: [pp.live.cpu; 2],
            trim: 0,
            recover: false,
            sustained: Sustained::default(),
            pp,
            sp,
            faulty: false,
            stage: "probe",
            cleanup_error: None,
        })
    }

    /// Last confirmed CPU rates.
    pub fn current(&self) -> [u32; 3] {
        self.current
    }

    /// Effective cap in kHz after OPP rounding.
    pub fn cap(&self, cluster: Cluster) -> u32 {
        self.cap[cluster as usize]
    }

    /// Combine kernel and board limits in kHz before generic verification.
    pub fn limits(&self, c: Cluster, min: u32, max: u32) -> (u32, u32) {
        let (floor, ceiling) = self.ppm[c as usize].limits(c, min, max, self.cap(c));
        // A short interactive minimum outranks the sustained target. A
        // thermal ceiling still outranks both via the limits above.
        let soft = self.sustained.limit(c);
        let high = if soft < floor {
            c.table()
                .iter()
                .find(|o| o.khz >= floor)
                .map_or(ceiling, |o| o.khz)
        } else {
            soft
        };
        (floor, ceiling.min(high))
    }

    /// Update the soft multicore budget. The shell refreshes the Linux
    /// policy limits outside the sleeping DVFS lock only on a tier change.
    pub fn sustained(&mut self, busy: u16, peak: Option<i32>) -> bool {
        self.sustained.update(busy, peak)
    }

    /// Current soft limit, independent of thermal or user QoS requests.
    pub fn sustained_limit(&self, c: Cluster) -> u32 {
        self.sustained.limit(c)
    }
    /// Read the unmodified PowerHAL request.
    pub fn ppm(&self, c: Cluster, max: bool) -> i32 {
        let vote = self.ppm[c as usize];
        if max {
            vote.max
        } else {
            vote.min
        }
    }
    /// Store a minimum or maximum vote for the next policy refresh.
    pub fn set_ppm(&mut self, c: Cluster, max: bool, khz: i32) -> HwResult {
        if khz < -1 {
            return Err(HwError::Invalid);
        }
        let vote = &mut self.ppm[c as usize];
        if max {
            vote.max = khz
        } else {
            vote.min = khz
        }
        Ok(())
    }
    /// Whether CCI uses the performance map instead of the normal map.
    pub fn cci_perf(&self) -> bool {
        self.perf
    }

    /// A mode-only change must not retune any CPU, including inherited
    /// boot frequencies. Confirm SP before raising CCI, release it last.
    pub fn set_cci_perf(&mut self, perf: bool) -> HwResult {
        if self.faulty {
            return Err(HwError::Io);
        }
        self.recover_trim()?;
        let cci = cci_opp(self.opp_idx, perf)?;
        let little = LITTLE
            .get(
                15usize
                    .checked_sub(self.opp_idx[0])
                    .ok_or(HwError::Invalid)?,
            )
            .ok_or(HwError::Invalid)?;
        let need = curve::vote(little.selector, self.trim).max(cci.selector);
        self.settled_cci = None;
        let old = self.clocks.rate_khz(CCI_DOMAIN)?;
        let boot = old == BOOT_CCI && self.clocks.rate_khz(0)? == BOOT_LITTLE;
        retry(|| self.sp.confirm(&mut self.bus, &mut self.pmic, boot))?;
        if self.pp.pending.is_some() {
            retry(|| self.pp.confirm(&mut self.bus, &mut self.pmic, false))?;
        }
        // LK's equal CPU/SRAM selectors are valid only at the boot clocks.
        if self.sp.live.cpu > CPU_CEILING {
            self.sp
                .move_to(&mut self.bus, &mut self.pmic, CPU_CEILING, boot)?;
        }
        if need > self.sp.live.cpu {
            self.sp
                .move_to(&mut self.bus, &mut self.pmic, need, false)?;
        }
        if old != cci.khz {
            self.clocks.retune(CCI_DOMAIN, cci.khz)?;
        }
        self.perf = perf;
        if need < self.sp.live.cpu || self.sp.live.sram > target_sram(need) {
            self.check_rates(true, false, Some(cci.khz))?;
            self.sp
                .move_to(&mut self.bus, &mut self.pmic, need, false)?;
        }
        self.settled_cci = Some(cci.khz);
        Ok(())
    }

    /// Latch thermal ceilings before any fallible rail recovery.
    pub fn record_cap(&mut self, cluster: Cluster, max: i32) -> HwResult {
        let limit = if max <= 0 { u32::MAX } else { max as u32 };
        let index = clamp_opp_index(cluster, 15, limit);
        let cap = cluster.table().get(index).ok_or(HwError::Invalid)?.khz;
        self.cap[cluster as usize] = cap;
        Ok(())
    }

    /// Apply an already recorded cap and retain it on any failure.
    pub fn enforce_cap(&mut self, cluster: Cluster) -> HwResult {
        if self.current[cluster as usize] > self.cap(cluster) {
            self.target(cluster, 15)?;
        } else {
            self.cleanup_error = None;
        }
        Ok(())
    }

    /// Apply a thermal vote synchronously, retaining the cap on failure.
    pub fn set_cap(&mut self, cluster: Cluster, max: i32) -> HwResult {
        self.record_cap(cluster, max)?;
        self.enforce_cap(cluster)
    }

    /// Execute a Linux table request with the same ordering as a thermal vote.
    pub fn target(&mut self, cluster: Cluster, request: usize) -> HwResult {
        self.cleanup_error = None;
        if self.faulty {
            return Err(HwError::Io);
        }
        if request >= 16 {
            return Err(HwError::Invalid);
        }
        self.recover_trim()?;
        let idx = clamp_opp_index(cluster, request, self.cap(cluster));
        let result = self.transition(cluster, idx);
        if let Some(err) = result.err().or(self.cleanup_error) {
            // A transient park failure leaves the PLL unchanged. PMIF busy
            // leaves a confirmed or pending step to recheck on the next call.
            // A lost rail response can be revalidated against its exact
            // endpoints. It must not permanently disable thermal downshifts.
            // A lost clock reference still requires quarantine.
            if self.pp.pending.is_none() && self.sp.pending.is_none() {
                self.faulty |= matches!(err.to_errno(), -5 | -19 | -110);
            }
            if transient(err) && result.is_err() {
                return Err(HwError::Again);
            }
        }
        result
    }

    fn transition(&mut self, cluster: Cluster, idx: usize) -> HwResult {
        let opp = *cluster.table().get(idx).ok_or(HwError::Invalid)?;
        let mut votes = self.opp_idx;
        votes[cluster as usize] = 15 - idx;
        let cci = cci_opp(votes, self.perf)?;
        let little = LITTLE
            .get(15usize.checked_sub(votes[0]).ok_or(HwError::Invalid)?)
            .ok_or(HwError::Invalid)?;
        let sp_need = curve::vote(little.selector, self.trim).max(cci.selector);
        let mut pp_votes = self.pp_votes;
        match cluster {
            Cluster::Little => (),
            Cluster::Big => pp_votes[0] = opp.selector,
            Cluster::Prime => pp_votes[1] = opp.selector,
        }
        let pp_need = curve::vote(pp_votes[0].max(pp_votes[1]), self.trim);
        let sp_touch = self.sp.live.cpu > CPU_CEILING || self.sp.needs_feedback(sp_need);
        let pp_touch = self.pp.needs_feedback(pp_need);
        // BOOT_CCI is not a table rate. A settled match excludes LK handoff
        // and avoids even the IRQ-off rate read for a repeated request.
        if opp.khz == self.current[cluster as usize]
            && !sp_touch
            && !pp_touch
            && self.settled_cci == Some(cci.khz)
        {
            self.stage = "unchanged";
            self.opp_idx = votes;
            self.pp_votes = pp_votes;
            return Ok(());
        }

        self.settled_cci = None;
        self.stage = "feedback";
        let old_cci = self.clocks.rate_khz(CCI_DOMAIN)?;
        let boot = old_cci == BOOT_CCI && self.clocks.rate_khz(0)? == BOOT_LITTLE;
        if boot || sp_touch {
            retry(|| self.sp.confirm(&mut self.bus, &mut self.pmic, boot))?;
        }
        if pp_touch {
            retry(|| self.pp.confirm(&mut self.bus, &mut self.pmic, false))?;
        }
        if self.sp.live.cpu > CPU_CEILING {
            self.stage = "handoff";
            self.sp
                .move_to(&mut self.bus, &mut self.pmic, CPU_CEILING, boot)?;
        }
        if sp_need > self.sp.live.cpu {
            self.stage = "sp_up";
            self.sp
                .move_to(&mut self.bus, &mut self.pmic, sp_need, false)?;
        }
        if cci.khz > old_cci {
            self.stage = "cci_up";
            self.clocks.retune(CCI_DOMAIN, cci.khz)?;
        }
        if pp_need > self.pp.live.cpu {
            self.stage = "pp_up";
            self.pp
                .move_to(&mut self.bus, &mut self.pmic, pp_need, false)?;
        }
        self.stage = "cpu_pll";
        match cluster {
            Cluster::Little => self.clocks.retune(0, opp.khz)?,
            Cluster::Big => self.clocks.retune_a78(1..=3, opp.khz)?,
            Cluster::Prime => self.clocks.retune_a78(4..=4, opp.khz)?,
        }
        self.current[cluster as usize] = opp.khz;
        self.opp_idx = votes;
        self.pp_votes = pp_votes;
        // Linux must see a successful CPU transition even if surplus voltage
        // cannot be released. Never lower SP until CCI is confirmed.
        // At the policy floor there may be no next request to drain a
        // transient PMIF or parking failure. Only retry the release phase.
        self.cleanup_error = retry(|| self.release(pp_need, old_cci, cci.khz, sp_need)).err();
        if self.cleanup_error.is_none() {
            self.settled_cci = Some(cci.khz);
        }
        Ok(())
    }

    fn release(&mut self, pp: u8, old_cci: u32, cci: u32, sp: u8) -> HwResult {
        // A previous release attempt may have written a selector before
        // losing feedback. Resolve it before changing another rail or clock.
        if self.pp.pending.is_some() {
            self.pp.confirm(&mut self.bus, &mut self.pmic, false)?;
        }
        if self.sp.pending.is_some() {
            self.sp.confirm(&mut self.bus, &mut self.pmic, false)?;
        }
        if pp < self.pp.live.cpu || self.pp.live.sram > target_sram(pp) {
            self.stage = "pp_down";
            self.check_rates(false, true, None)?;
            self.pp.move_to(&mut self.bus, &mut self.pmic, pp, false)?;
        }
        if cci < old_cci {
            self.stage = "cci_down";
            self.clocks.retune(CCI_DOMAIN, cci)?;
        }
        if sp < self.sp.live.cpu || self.sp.live.sram > target_sram(sp) {
            self.stage = "sp_down";
            self.check_rates(true, false, Some(cci))?;
            self.sp.move_to(&mut self.bus, &mut self.pmic, sp, false)?;
        }
        Ok(())
    }
}

/// Per-policy monotonic log deadline. Caller serializes transitions.
pub fn log_due(next: &mut u64, now: u64) -> bool {
    if now < *next {
        return false;
    }
    *next = now.saturating_add(1_000_000_000);
    true
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{Access, MockDelay, MockMmio, MockRegmap};
    use std::{collections::BTreeMap, vec::Vec};

    std::thread_local! {static LOCKED:core::cell::Cell<bool>=const {core::cell::Cell::new(false)};}
    #[test]
    fn boot_window_expires_even_for_late_probe() {
        assert_eq!(boot_latency_ms(0), 75_000);
        assert_eq!(boot_latency_ms(48_000_000_000), 27_000);
        assert_eq!(boot_latency_ms(74_999_999_999), 1);
        assert_eq!(boot_latency_ms(75_000_000_000), 0);
        assert_eq!(boot_latency_ms(u64::MAX), 0);
    }

    #[test]
    fn cpufreq_irq_bounds() {
        let mut ctl = policy();
        let mut next = [0; 3];
        let mut lines = [0; 3];
        for tick in 0..1000 {
            for cluster in [Cluster::Little, Cluster::Big, Cluster::Prime] {
                ctl.target(cluster, tick % 2).unwrap();
                assert!(!LOCKED.get());
                if log_due(&mut next[cluster as usize], tick as u64 * 2_000_000) {
                    lines[cluster as usize] += 1;
                }
            }
        }
        assert_eq!(lines, [2; 3]);
    }
    #[derive(Default)]
    struct TestLock(core::cell::Cell<usize>);
    impl MuxLock for TestLock {
        fn with<T>(&self, op: impl FnOnce() -> T) -> T {
            self.0.set(self.0.get() + 1);
            assert!(!LOCKED.replace(true));
            let result = op();
            assert!(LOCKED.replace(false));
            result
        }
    }

    type Clocks = PllBank<MockMmio, MockDelay, TestLock>;
    const LIVE_DIV: u32 = (8 << 17) | ARMPLL | 0x41;

    fn clocks() -> Clocks {
        let mut pll = MockMmio::default();
        let mut mux = MockMmio::default();
        for (id, (con1, div)) in DOMAINS.into_iter().enumerate() {
            let khz = match id {
                0 => BOOT_LITTLE,
                CCI_DOMAIN => BOOT_CCI,
                _ => 730_000,
            };
            pll.regs
                .insert(con1, encode_pcw(id, khz).unwrap() | (1 << 28));
            pll.regs.insert(con1 - 4, 1);
            mux.regs.insert(div, LIVE_DIV);
        }
        PllBank::new(pll, mux, MockDelay::default(), TestLock::default())
    }

    #[test]
    fn all_64_opps_have_zero_khz_error_including_parked_psci() {
        let mut c = clocks();
        let mut count = 0;
        for (domain, table) in [(0, LITTLE), (1, BIG), (4, PRIME), (5, CCI)] {
            let (con1, div) = DOMAINS[domain];
            for opp in table {
                let word = encode_pcw(domain, opp.khz).unwrap();
                c.regs.pll.regs.insert(con1, word);
                for src in [0, ARMPLL] {
                    c.regs.mux.regs.insert(div, (8 << 17) | src);
                    assert_eq!(c.rate_khz(domain), Ok(opp.khz), "domain {domain}, {opp:?}");
                }
                count += 1;
            }
        }
        assert_eq!(count, 64);
        // PLL capability is independent of this unit's 26G26G EEM bin.
        c.regs
            .pll
            .regs
            .insert(0x21c, encode_pcw(4, 3_000_000).unwrap());
        assert_eq!(c.rate_khz(4), Ok(3_000_000));
        assert_eq!(PRIME[15], opp(2600, 142));
    }

    #[test]
    fn divider_thresholds_boot_exception_and_invalid_inputs() {
        for (id, khz, post) in [
            (0, 749_999, 2),
            (0, 750_000, 1),
            (0, 1_624_000, 1),
            (0, 1_625_000, 0),
            (1, 1_623_999, 1),
            (4, 1_624_000, 0),
            (5, BOOT_CCI, 2),
            (1, BOOT_CCI, 1),
        ] {
            assert_eq!(encode_pcw(id, khz).unwrap() >> 24, post);
        }
        let mut c = clocks();
        assert_eq!(c.rate_khz(6), Err(HwError::Invalid));
        assert_eq!(c.retune(1, 700_000), Err(HwError::Invalid));
        assert_eq!(c.retune(0, 123), Err(HwError::Invalid));
        assert_eq!(c.retune_a78(1..=2, 902_000), Err(HwError::Invalid));
        c.regs.mux.regs.insert(0x2a0, 7 << 17);
        assert_eq!(c.rate_khz(0), Err(HwError::Io));
        c.regs.pll.regs.insert(0x21c, 7 << 24);
        assert_eq!(c.rate_khz(4), Err(HwError::Io));
    }

    fn tune(c: &mut Clocks, id: usize) -> HwResult {
        match id {
            0 => c.retune(0, 2_000_000),
            1 => c.retune_a78(1..=3, 2_600_000),
            4 => c.retune_a78(4..=4, 2_529_000),
            _ => c.retune(5, 1_540_000),
        }
    }

    fn writes(io: &MockMmio) -> Vec<(usize, u32)> {
        io.log
            .iter()
            .filter_map(|access| match *access {
                Access::Write(reg, val) => Some((reg, val)),
                _ => None,
            })
            .collect()
    }

    #[test]
    fn retune_parks_toggles_preserves_bits_and_repeated_request_is_noop() {
        for (first, last, khz) in [
            (0, 0, 2_000_000),
            (1, 3, 2_600_000),
            (4, 4, 2_529_000),
            (5, 5, 1_540_000),
        ] {
            let mut c = clocks();
            tune(&mut c, first).unwrap();
            let changes = writes(&c.regs.pll);
            let muxes = writes(&c.regs.mux);
            let group = &DOMAINS[first..=last];
            for (i, &(con1, div)) in group.iter().enumerate() {
                let word = encode_pcw(first, khz).unwrap() | (1 << 28);
                assert_eq!(muxes[i], (div, LIVE_DIV & !SRC));
                assert_eq!(muxes[i + group.len()], (div, LIVE_DIV));
                assert_eq!(changes[2 * i], (con1, word));
                assert_eq!(changes[2 * i + 1], (con1, word | TOGGLE));
                assert_eq!(c.rate_khz(first + i), Ok(khz));
            }
            tune(&mut c, first).unwrap();
            assert_eq!(writes(&c.regs.pll), changes);
            assert_eq!(writes(&c.regs.mux), muxes);
            assert_eq!(c.regs.delay.elapsed_us, 20);
        }
    }

    #[test]
    fn retune_retries_park_after_dropping_irq_lock() {
        for first in [0, 1, 4, 5] {
            let mut c = clocks();
            let div = DOMAINS[first].1;
            // Initial divider read, 16 contended write/readbacks, restore.
            c.regs.mux.script(div, [Ok(LIVE_DIV); 34]);
            tune(&mut c, first).unwrap();
            assert_eq!(c.regs.delay.elapsed_us, 16 + 5 + 20);
            assert_eq!(c.regs.mux.regs[&div], LIVE_DIV);
        }
    }

    #[test]
    fn permanent_park_contention_is_retryable_without_pll_writes() {
        for first in [0, 1, 4, 5] {
            let mut c = clocks();
            let last = if first == 1 { 3 } else { first };
            c.regs.mux.script(DOMAINS[last].1, [Ok(LIVE_DIV); 120]);
            assert_eq!(tune(&mut c, first), Err(HwError::Again));
            assert_eq!(c.regs.delay.elapsed_us, 3 * 16 + 2 * 5);
            assert!(writes(&c.regs.pll).is_empty());
            if first == 1 {
                assert_eq!(c.regs.mux.regs[&0x2a4], LIVE_DIV);
                assert_eq!(c.regs.mux.regs[&0x2a8], LIVE_DIV);
            }
        }
    }

    #[test]
    fn write_mismatch_rolls_back_entire_group_before_restoring_muxes() {
        for first in [0, 1, 4, 5] {
            let mut c = clocks();
            let last = if first == 1 { 3 } else { first };
            let con1 = DOMAINS[last].0;
            let saved = c.regs.pll.regs.clone();
            c.regs.pll.script(con1, [Ok(saved[&con1]), Ok(0)]);
            assert_eq!(tune(&mut c, first), Err(HwError::Io));
            for &(reg, div) in &DOMAINS[first..=last] {
                assert_eq!(c.regs.pll.regs[&reg], saved[&reg] | TOGGLE);
                assert_eq!(c.regs.mux.regs[&div], LIVE_DIV);
            }
            assert_eq!(c.regs.delay.elapsed_us, 40);
        }
    }

    #[test]
    fn no_restore_for_powered_down_sibling() {
        let mut c = clocks();
        c.regs.pll.regs.insert(0x238, 0);
        tune(&mut c, 1).unwrap();
        assert_eq!(c.regs.mux.regs[&0x2a8], LIVE_DIV & !SRC);
        assert_eq!(c.rate_khz(2), Ok(2_600_000));
        assert_eq!(c.regs.mux.regs[&0x2ac], LIVE_DIV);
    }

    #[test]
    fn cpu_pm_restores_only_enabled_cpu_and_cci_for_all_cpus() {
        for cpu in 0..=8u32 {
            for mask in 0..4 {
                let mut c = clocks();
                let id = cpu.saturating_sub(3) as usize;
                for (i, (con1, div)) in DOMAINS.into_iter().enumerate() {
                    c.regs
                        .pll
                        .regs
                        .insert(con1 - 4, if i == 5 { mask >> 1 } else { mask & 1 });
                    c.regs.mux.regs.insert(div, LIVE_DIV & !SRC);
                }
                c.restore_cpu_mux(cpu).unwrap();
                for (i, (_, div)) in DOMAINS.into_iter().enumerate() {
                    let enabled =
                        cpu < 8 && ((i == id && mask & 1 != 0) || (i == 5 && mask & 2 != 0));
                    assert_eq!(
                        c.regs.mux.regs[&div],
                        if enabled { LIVE_DIV } else { LIVE_DIV & !SRC }
                    );
                }
                let log = writes(&c.regs.mux);
                c.restore_cpu_mux(cpu).unwrap();
                assert_eq!(writes(&c.regs.mux), log);
            }
        }
    }

    #[test]
    fn pmif_protocol_uses_microsecond_deadlines_and_acknowledges_reads() {
        let mut bus = PmifBus::new(MockMmio::default(), MockDelay::default());
        bus.io
            .script(STA, [Ok(2), Ok(0), Ok(2), Ok(12), Ok(12), Ok(0)]);
        bus.io.regs.insert(RDATA, 0xabcd);
        assert_eq!(bus.read(PP, ELR0), Ok(0xcd));
        assert_eq!(bus.delay.elapsed_us, 3);
        bus.write(SP, ELR4, 104).unwrap();
        assert_eq!(bus.delay.elapsed_us, 5);
        assert_eq!(
            writes(&bus.io),
            [
                (ACC, 0xc6001449),
                (VLD_CLR, 1),
                (WDATA, 104),
                (ACC, 0xe700144d)
            ]
        );
        bus.io.regs.insert(STA, 2);
        assert_eq!(bus.write(SP, ELR0, 98), Err(HwError::Busy));
        assert_eq!(bus.delay.elapsed_us, 55);
        bus.io.regs.insert(STA, 0);
        assert_eq!(bus.read(S3, ELR0), Err(HwError::Timeout));
        assert_eq!(bus.delay.elapsed_us, 1055);
        bus.io.script(STA, [Ok(0)]);
        bus.io.regs.insert(STA, 2);
        assert_eq!(bus.write(S3, ELR0, 1), Err(HwError::Timeout));
        assert_eq!(bus.delay.elapsed_us, 2057);
        assert_eq!(bus.read(9, ELR0), Err(HwError::Invalid));
    }

    // Emulate the software channel rather than bypassing PMIF in rail tests.
    #[derive(Default)]
    struct Bucks {
        regs: BTreeMap<(u8, u16), u8>,
        accesses: usize,
        commands: Vec<u8>,
        writes: Vec<(u8, u16, u8)>,
        valid: bool,
        data: u8,
        busy: usize,
        freeze: bool,
        timeout_after_write: bool,
        defer_one_read: bool,
    }

    impl Mmio for Bucks {
        fn read32(&mut self, off: usize) -> HwResult<u32> {
            assert!(!LOCKED.get());
            self.accesses += 1;
            match off {
                STA if self.busy > 0 => {
                    self.busy -= 1;
                    Ok(2)
                }
                STA => Ok(if self.valid { WAIT_VLD_CLR } else { 0 }),
                RDATA if self.valid => Ok(u32::from(self.data)),
                _ => Err(HwError::Io),
            }
        }

        fn write32(&mut self, off: usize, val: u32) -> HwResult {
            assert!(!LOCKED.get());
            self.accesses += 1;
            match off {
                WDATA => self.data = val as u8,
                VLD_CLR if self.valid && val == 1 => self.valid = false,
                ACC if !self.valid && val >> 30 == 3 => {
                    let sid = ((val >> 24) & 15) as u8;
                    self.commands.push(sid);
                    let reg = val as u16;
                    if val & (1 << 29) == 0 {
                        self.data = *self.regs.get(&(sid, reg)).unwrap_or(&0);
                        self.valid = true;
                        if self.defer_one_read {
                            self.defer_one_read = false;
                            self.busy = 1001;
                        }
                    } else {
                        if self.timeout_after_write {
                            self.timeout_after_write = false;
                            self.busy = 1001;
                        }
                        self.writes.push((sid, reg, self.data));
                        self.regs.insert((sid, reg), self.data);
                        if !self.freeze {
                            match reg {
                                ELR0 => {
                                    self.regs.insert((sid, VBUCK1_DBG0), self.data);
                                }
                                ELR4 => {
                                    self.regs.insert((sid, VBUCK3_DBG0), self.data);
                                }
                                BUCK_TOP_CON0_SET | BUCK_TOP_CON0_CLR => {
                                    let en = self.regs.entry((sid, BUCK_TOP_CON0)).or_default();
                                    if reg == BUCK_TOP_CON0_SET {
                                        *en |= self.data;
                                    } else {
                                        *en &= !self.data;
                                    }
                                    self.regs.insert(
                                        (sid, VBUCK1_DBG4),
                                        u8::from(reg == BUCK_TOP_CON0_SET),
                                    );
                                }
                                _ => (),
                            }
                        }
                    }
                }
                _ => return Err(HwError::Io),
            }
            Ok(())
        }
    }

    #[derive(Default)]
    struct Sram(MockRegmap);

    impl Regmap for Sram {
        fn read(&mut self, reg: u32) -> HwResult<u32> {
            self.0.read(reg)
        }
        fn write(&mut self, reg: u32, val: u32) -> HwResult {
            self.0.write(reg, val)
        }
        fn update_bits(&mut self, reg: u32, mask: u32, val: u32) -> HwResult {
            self.0.update_bits(reg, mask, val)?;
            for supply in [A78, A55_CCI] {
                if reg == supply.sram_elr {
                    self.0.write(supply.sram_monitor, val << 8)?;
                }
            }
            Ok(())
        }
    }

    type Bus = PmifBus<Bucks, MockDelay>;
    type Policy = Dvfs<MockMmio, MockDelay, TestLock, Bucks, Sram>;

    fn supplies() -> (Bus, Sram) {
        let mut bus = PmifBus::new(Bucks::default(), MockDelay::default());
        let mut map = Sram::default();
        for (s, cpu, sram) in [(A78, 104, 120), (A55_CCI, 160, 160)] {
            bus.io.regs.insert((s.sid, s.elr), cpu);
            bus.io.regs.insert((s.sid, s.monitor), cpu);
            bus.io.regs.insert((s.sid, s.enable), 1);
            map.write(s.sram_elr, 0x8000 | (sram - 80)).unwrap();
            map.write(s.sram_monitor, (sram - 80) << 8).unwrap();
        }
        (bus, map)
    }

    fn policy() -> Policy {
        let (bus, map) = supplies();
        Dvfs::probe(clocks(), bus, map).unwrap()
    }

    fn idle_policy() -> Policy {
        let mut ctl = policy();
        for cluster in [Cluster::Little, Cluster::Big, Cluster::Prime] {
            ctl.target(cluster, 0).unwrap();
        }
        ctl.bus.io.accesses = 0;
        ctl.bus.io.commands.clear();
        ctl.pmic.0 .0.log.clear();
        ctl.clocks.regs.pll.log.clear();
        ctl.clocks.regs.mux.log.clear();
        ctl.clocks.lock.0.set(0);
        ctl
    }

    #[test]
    fn lk_rates_snap_up_in_every_policy_registration_order() {
        let clusters = [Cluster::Little, Cluster::Big, Cluster::Prime];
        for [a, b, c] in [
            [0, 1, 2],
            [0, 2, 1],
            [1, 0, 2],
            [1, 2, 0],
            [2, 0, 1],
            [2, 1, 0],
        ] {
            let mut ctl = policy();
            for i in [a, b, c] {
                let cluster = clusters[i];
                let index = cluster.initial_index(ctl.current[i]).unwrap().unwrap();
                ctl.target(cluster, index).unwrap();
                assert_eq!(ctl.cleanup_error, None);
                assert_eq!(cluster.initial_index(ctl.current[i]), Ok(None));
            }
            assert_eq!(ctl.current, [1_800_000, 902_000, 921_000]);
            assert!(ctl.pp.pending.is_none() && ctl.sp.pending.is_none());
        }
        assert_eq!(Cluster::Prime.initial_index(0), Err(HwError::Io));
        assert_eq!(Cluster::Little.initial_index(2_100_000), Ok(Some(15)));
    }

    #[test]
    fn failed_preflight_cannot_be_skipped_on_a_same_voltage_step() {
        for supply in [A78, A55_CCI] {
            let mut ctl = idle_policy();
            ctl.bus.io.regs.insert((supply.sid, supply.enable), 0);
            let result = if supply.sid == PP {
                ctl.target(Cluster::Big, 15)
            } else {
                ctl.set_cci_perf(true)
            };
            assert_eq!(result, Err(HwError::Range));
            assert_eq!(ctl.target(Cluster::Big, 1), Err(HwError::Range));
            assert_eq!(ctl.current[1], BIG[0].khz);
            assert!(writes(&ctl.clocks.regs.pll).is_empty());
            ctl.bus.io.regs.insert((supply.sid, supply.enable), 1);
            ctl.target(Cluster::Big, 1).unwrap();
            assert!(ctl.pp.pending.is_none() && ctl.sp.pending.is_none());
        }
    }

    #[test]
    fn ambiguous_cci_voltage_write_blocks_same_selector_upclock() {
        let mut ctl = idle_policy();
        ctl.target(Cluster::Big, 6).unwrap();
        ctl.set_cci_perf(true).unwrap();
        assert_eq!(ctl.sp.live.cpu, LITTLE[11].selector);
        ctl.bus.io.timeout_after_write = true;
        assert_eq!(ctl.set_cci_perf(false), Err(HwError::Timeout));
        assert!(ctl.bus.io.regs[&(SP, A55_CCI.monitor)] < LITTLE[11].selector);
        assert_eq!(ctl.target(Cluster::Little, 11), Err(HwError::Range));
        assert_eq!(ctl.current[0], LITTLE[0].khz);
        assert!(ctl.sp.pending.is_some());
    }

    #[test]
    fn same_voltage_big_step_skips_both_buses() {
        let mut ctl = idle_policy();
        assert_eq!(ctl.current[1], 437_000);
        ctl.target(Cluster::Big, 1).unwrap();
        assert_eq!(ctl.current[1], 700_000);
        assert_eq!(ctl.opp_idx[1], 14);
        assert_eq!(ctl.bus.io.accesses, 0);
        assert!(ctl.pmic.0 .0.log.is_empty());
        assert!(!writes(&ctl.clocks.regs.pll).is_empty());
    }

    #[test]
    fn little_step_leaves_pp_untouched() {
        let mut ctl = idle_policy();
        ctl.target(Cluster::Little, 15).unwrap();
        assert!(ctl.bus.io.commands.contains(&SP));
        assert!(!ctl.bus.io.commands.contains(&PP));
        for access in &ctl.pmic.0 .0.log {
            let (Access::Read(reg, _) | Access::Write(reg, _)) = access;
            assert_ne!(*reg, A78.sram_elr as usize);
            assert_ne!(*reg, A78.sram_monitor as usize);
        }
    }

    #[test]
    fn pending_pp_blocks_unrelated_clock_change_until_confirmed() {
        let mut ctl = idle_policy();
        // Lose feedback after the first PP write. The old vote still matches
        // the cached live pair, so only pending can force the next PP check.
        ctl.pmic
            .0
             .0
            .script(A78.sram_monitor as usize, [Ok(40 << 8), Err(HwError::Busy)]);
        assert_eq!(ctl.target(Cluster::Big, 15), Err(HwError::Again));
        assert!(ctl.pp.pending.is_some());
        ctl.pmic
            .0
             .0
            .script(A78.sram_monitor as usize, [Err(HwError::Busy); 3]);
        ctl.clocks.regs.pll.log.clear();
        assert_eq!(ctl.target(Cluster::Little, 1), Err(HwError::Again));
        assert!(writes(&ctl.clocks.regs.pll).is_empty());
        assert!(ctl.pp.pending.is_some());
        ctl.target(Cluster::Little, 1).unwrap();
        assert_eq!(ctl.pp.pending, None);
        assert_eq!(ctl.pp.live.cpu, 90);
    }

    #[test]
    fn unchanged_target_skips_buses_and_mux_lock() {
        let mut ctl = idle_policy();
        ctl.target(Cluster::Prime, 0).unwrap();
        assert_eq!(ctl.bus.io.accesses, 0);
        assert!(ctl.pmic.0 .0.log.is_empty());
        assert_eq!(ctl.clocks.lock.0.get(), 0);
        assert!(ctl.clocks.regs.pll.log.is_empty());
        assert!(ctl.clocks.regs.mux.log.is_empty());
    }

    #[test]
    fn every_runtime_rail_pair_transition_is_bounded_and_safe() {
        for supply in [A78, A55_CCI] {
            for start in CPU_MIN..=CPU_CEILING {
                for target in CPU_MIN..=CPU_CEILING {
                    let mut pair = RailPair {
                        supply,
                        live: Rails {
                            cpu: start,
                            sram: target_sram(start),
                        },
                        pending: None,
                        alternate: None,
                    };
                    for _ in 0..20 {
                        let next = pair.next(target, false).unwrap();
                        if next == pair.live {
                            break;
                        }
                        assert_ne!(pair.live.cpu != next.cpu, pair.live.sram != next.sram);
                        assert!(pair.live.cpu.abs_diff(next.cpu) <= 8);
                        assert!(pair.live.sram.abs_diff(next.sram) <= 8);
                        assert!(supply.valid(next, false));
                        pair.live = next;
                    }
                    assert_eq!(
                        pair.live,
                        Rails {
                            cpu: target,
                            sram: target_sram(target)
                        }
                    );
                }
            }
        }
    }

    #[test]
    fn pp_sp_moves_update_live_feedback_and_preserve_sram_upper_bits() {
        let mut ctl = policy();
        for pair in [&mut ctl.pp, &mut ctl.sp] {
            for target in [88, 142, 89, 132, 104] {
                let start = ctl.bus.io.writes.len();
                pair.move_to(&mut ctl.bus, &mut ctl.pmic, target, true)
                    .unwrap();
                assert!(ctl.bus.io.writes.len() > start + 1);
                assert_eq!(
                    pair.live,
                    Rails {
                        cpu: target,
                        sram: target_sram(target)
                    }
                );
                assert_eq!(pair.pending, None);
                assert_eq!(
                    ctl.pmic.read(pair.supply.sram_elr).unwrap() & 0x8000,
                    0x8000
                );
                pair.confirm(&mut ctl.bus, &mut ctl.pmic, false).unwrap();
            }
        }
    }

    #[test]
    fn lk_equal_1v_handoff_only_with_boot_clocks() {
        let mut ctl = policy();
        assert_eq!(ctl.sp.next(124, false), Err(HwError::Range));
        ctl.sp
            .move_to(&mut ctl.bus, &mut ctl.pmic, 142, true)
            .unwrap();
        assert_eq!(
            ctl.bus.io.writes,
            [(SP, ELR4, 152), (SP, ELR4, 144), (SP, ELR4, 142)]
        );
        assert_eq!(
            ctl.sp.live,
            Rails {
                cpu: 142,
                sram: 158
            }
        );
        ctl.sp
            .move_to(&mut ctl.bus, &mut ctl.pmic, HANDOFF, true)
            .unwrap();
        assert_eq!(
            ctl.sp.live,
            Rails {
                cpu: 160,
                sram: 160
            }
        );
        assert_eq!(ctl.pp.next(HANDOFF, true), Err(HwError::Range));
        let mut c = clocks();
        c.retune(0, 1_800_000).unwrap();
        let (bus, map) = supplies();
        assert!(matches!(Dvfs::probe(c, bus, map), Err(HwError::Range)));
    }

    #[test]
    fn feedback_waits_twenty_times_and_rejects_disabled_buck() {
        let (mut bus, mut map) = supplies();
        map.0 .0.script(0x1e90, [Ok(0); 20]);
        assert!(A78.feedback(&mut bus, &mut map, false).is_ok());
        assert_eq!(bus.delay.elapsed_us, 200);
        bus.io.regs.insert((PP, VBUCK1_DBG0), 103);
        assert_eq!(A78.feedback(&mut bus, &mut map, false), Err(HwError::Range));
        assert_eq!(bus.delay.elapsed_us, 400);
        bus.io.regs.insert((PP, VBUCK1_DBG4), 0);
        assert_eq!(A78.feedback(&mut bus, &mut map, false), Err(HwError::Range));
        assert_eq!(bus.delay.elapsed_us, 400);
    }

    #[test]
    fn pmif_busy_or_regmap_again_never_poison_policy() {
        let mut ctl = policy();
        ctl.bus.io.busy = 51;
        ctl.pmic.0 .0.script(0x1b44, [Err(HwError::Errno(-11))]);
        ctl.target(Cluster::Little, 0).unwrap();
        assert_eq!(ctl.current[0], 500_000);
        ctl.bus.io.busy = 153;
        assert_eq!(ctl.target(Cluster::Big, 15), Err(HwError::Again));
        assert!(!ctl.faulty);
        assert_eq!(ctl.current[1], 730_000);
        ctl.target(Cluster::Big, 15).unwrap();
        assert_eq!(ctl.current[1], 2_600_000);
    }

    #[test]
    fn missing_feedback_after_a_write_is_reconfirmed_before_next_step() {
        let mut ctl = policy();
        // First PP ascent raises SRAM. Fail the very next monitor read.
        ctl.pmic
            .0
             .0
            .script(0x1e90, [Ok(40 << 8), Err(HwError::Busy)]);
        assert_eq!(ctl.target(Cluster::Big, 15), Err(HwError::Again));
        assert_eq!(
            ctl.pp.live,
            Rails {
                cpu: 104,
                sram: 120
            }
        );
        assert_eq!(
            ctl.pp.pending,
            Some(Rails {
                cpu: 104,
                sram: 128
            })
        );
        assert!(!ctl.faulty);
        assert_eq!(ctl.current[1], 730_000);
        ctl.target(Cluster::Big, 15).unwrap();
        assert_eq!(
            ctl.pp.live,
            Rails {
                cpu: 142,
                sram: 158
            }
        );
        assert_eq!(ctl.pp.pending, None);
    }

    #[test]
    fn energy_model_all_48_ceilings_and_costs() {
        for c in [Cluster::Little, Cluster::Big, Cluster::Prime] {
            assert!(c.valid_energy());
            let mut last = (0, 0);
            for (opp, power) in c.table().iter().zip(POWER[c as usize]) {
                assert!(opp.khz > last.0 && power > last.1);
                for lower in [last.0 + 1, opp.khz] {
                    assert_eq!(c.active_power(lower as usize), Ok((opp.khz, power)));
                }
                last = (opp.khz, power);
            }
            assert_eq!(c.active_power(usize::MAX), Err(HwError::Invalid));
        }
    }

    #[test]
    fn ppm_respects_thermal_hardware_and_external_constraints() {
        let mut ctl = policy();
        let c = Cluster::Big;
        ctl.set_ppm(c, false, 2_600_000).unwrap();
        ctl.set_ppm(c, true, 2_100_000).unwrap();
        assert_eq!(ctl.limits(c, 0, u32::MAX), (1_985_000, 1_985_000));
        ctl.set_cap(c, 1_740_000).unwrap();
        assert_eq!(ctl.limits(c, 0, u32::MAX), (1_740_000, 1_740_000));
        ctl.set_ppm(c, false, -1).unwrap();
        ctl.set_ppm(c, true, -1).unwrap();
        assert_eq!(ctl.limits(c, 700000, 1500000), (700000, 1451000));
        ctl.set_cap(c, -1).unwrap();
        assert_eq!(ctl.limits(c, 437000, u32::MAX), (437000, 2600000));
    }

    #[test]
    fn cci_perf_persists_and_idle_sampler_rejects_resets() {
        let mut ctl = policy();
        let boot = ctl.current();
        ctl.set_cci_perf(true).unwrap();
        assert_eq!(ctl.current(), boot);
        assert_eq!(ctl.clocks.rate_khz(5), Ok(1_255_000));
        ctl.set_cci_perf(false).unwrap();
        ctl.target(Cluster::Little, 0).unwrap();
        let before = ctl.current();
        ctl.set_cci_perf(true).unwrap();
        assert_eq!(ctl.current(), before);
        ctl.target(Cluster::Prime, 15).unwrap();
        assert_eq!(ctl.clocks.rate_khz(5), Ok(1_700_000));
        assert_eq!(ctl.sp.live.cpu, 136);
        ctl.set_cci_perf(false).unwrap();
        assert_eq!(ctl.clocks.rate_khz(5), Ok(1_288_000));
        ctl.target(Cluster::Prime, 0).unwrap();
        assert_eq!(ctl.clocks.rate_khz(5), Ok(520_000));
        let mut sample = IdleSample::default();
        assert!(!sample.update(300_000, 300_000, true));
        assert!(sample.update(500_000, 499_500, true));
        assert!(!sample.update(700_000, 694_500, true));
        assert!(!sample.update(900_000, 894_500, false));
        assert!(!sample.update(1, 1, true));
    }

    #[test]
    fn idle_sampler_requires_monotonic_counters_and_available_cpu() {
        let sample = IdleSample {
            wall: 300_000,
            idle: 250_000,
        };
        for (wall, idle, available) in [
            (300_000, 250_000, true),
            (299_999, 250_000, true),
            (500_000, 249_999, true),
            (500_000, 450_000, false),
            (499_999, 449_999, true),
        ] {
            let mut s = sample;
            assert!(!s.update(wall, idle, available));
        }
    }

    #[test]
    fn idle_sampler_allows_one_percent_busy_and_rounding() {
        let mut sample = IdleSample::default();
        assert!(!sample.update(200_000, 200_000, true));
        assert!(sample.update(400_000, 399_500, true));
        assert!(sample.update(600_000, 597_500, true));
        assert!(!sample.update(800_000, 795_499, true));
        assert!(!sample.update(1_000_000, 990_499, true));
        assert!(sample.update(1_400_000, 1_386_499, true));
        assert!(sample.update(1_600_000, 1_586_500, true));
    }

    #[test]
    fn floor_interval_keeps_a78_busy_time_during_parallel_compilation() {
        let mut budget = Sustained::default();
        for _ in 0..5 {
            budget.update(400, Some(76_000));
        }
        let mut samples = [A78Sample::default(); 4];
        // PRIME happens to be at its floor when sampled, then wakes while
        // BIG keeps polling. Dropping its baseline would count 224%, not 304%.
        for (i, s) in samples.iter_mut().enumerate() {
            assert_eq!(s.observe(200_000, 0, i != 3, false), (0, false));
        }
        let slept = [50_000, 50_000, 52_000, 40_000];
        let mut load = 0;
        for (s, idle) in samples.iter_mut().zip(slept) {
            load += s.observe(400_000, idle, true, false).0;
        }
        assert_eq!(load, 304);
        assert!(!budget.update(load, Some(79_000)));
        assert_eq!(budget.limit(Cluster::Prime), 1_820_000);

        let mut single = 0;
        for (i, s) in samples.iter_mut().enumerate() {
            let idle = slept[i] + if i == 3 { 0 } else { 200_000 };
            single += s.observe(600_000, idle, i == 3, i != 3).0;
        }
        assert_eq!(single, 100);
        assert!(budget.update(single, Some(79_000)));
        assert_eq!(budget.limit(Cluster::Prime), 2_600_000);
    }

    #[test]
    fn floor_disarms_idle_qos_without_polling_across_a_long_gap() {
        let mut s = A78Sample::default();
        assert_eq!(s.observe(200_000, 0, true, true), (0, false));
        assert_eq!(s.observe(400_000, 200_000, true, true), (0, true));
        s.at_floor();
        assert_eq!(s.observe(600_000, 400_000, true, true), (0, false));
        assert_eq!(s.observe(800_000, 600_000, true, true), (0, true));
        assert_eq!(s.observe(1_000_000, 600_000, false, true), (100, false));
        assert_eq!(s.observe(1_200_000, 800_000, true, true), (0, false));
        assert_eq!(s.observe(2_000_000, 800_000, true, false), (0, false));
    }

    #[test]
    fn shared_rail_votes_and_cci_firmware_order() {
        let mut ctl = policy();
        assert_eq!(ctl.opp_idx, [1, 13, 14]);
        for cluster in [Cluster::Little, Cluster::Big, Cluster::Prime] {
            ctl.target(cluster, 15).unwrap();
        }
        assert_eq!(ctl.opp_idx, [0; 3]);
        assert_eq!(ctl.clocks.rate_khz(5), Ok(1_288_000));
        assert_eq!(ctl.sp.live.cpu, 132);
        assert_eq!(ctl.pp.live.cpu, 142);
        ctl.target(Cluster::Little, 0).unwrap();
        assert_eq!(ctl.sp.live.cpu, 122);
        ctl.target(Cluster::Big, 0).unwrap();
        assert_eq!(ctl.pp.live.cpu, 142);
        ctl.target(Cluster::Prime, 0).unwrap();
        assert_eq!(ctl.opp_idx, [15; 3]);
        assert_eq!(ctl.pp.live.cpu, 90);
        assert_eq!(ctl.sp.live.cpu, 89);
        assert_eq!(ctl.clocks.rate_khz(5), Ok(520_000));
    }

    #[test]
    fn every_cci_vote_matches_cpu_rates_and_shared_rail_limits() {
        for (l, little) in LITTLE.iter().rev().enumerate() {
            for b in 0..16 {
                for p in 0..16 {
                    for perf in [false, true] {
                        let cci = cci_opp([l, b, p], perf).unwrap();
                        let index = CCI_MAP[perf as usize][l][b.min(p)] as usize;
                        assert_eq!(cci, CCI[index]);
                        assert!(cci.khz >= cci_opp([l, b, p], false).unwrap().khz);
                        let cpu = little.selector.max(cci.selector);
                        let sram = target_sram(cpu);
                        assert!(A55_CCI.valid(Rails { cpu, sram }, false));
                    }
                }
            }
        }
    }

    #[test]
    fn either_a78_alone_ramps_cci_and_sp_back_to_idle() {
        for cluster in [Cluster::Big, Cluster::Prime] {
            let mut ctl = policy();
            for c in [Cluster::Little, Cluster::Big, Cluster::Prime] {
                ctl.target(c, 0).unwrap();
            }
            for (idx, khz, cpu, sram) in [
                (11, 1_092_000, 111, 127),
                (12, 1_182_000, 114, 130),
                (15, 1_288_000, 122, 138),
                (0, 520_000, 89, 120),
            ] {
                ctl.target(cluster, idx).unwrap();
                assert_eq!(ctl.cleanup_error, None);
                assert_eq!(ctl.clocks.rate_khz(CCI_DOMAIN), Ok(khz));
                assert_eq!(ctl.sp.live, Rails { cpu, sram });
            }
        }
    }

    #[test]
    fn final_downshift_retries_missing_feedback_without_another_governor_request() {
        let mut ctl = idle_policy();
        ctl.target(Cluster::Prime, 15).unwrap();
        ctl.pmic
            .0
             .0
            .script(A78.sram_monitor as usize, [Ok(78 << 8), Err(HwError::Busy)]);
        ctl.target(Cluster::Prime, 0).unwrap();
        assert_eq!(ctl.cleanup_error, None);
        assert_eq!(ctl.pp.pending, None);
        assert_eq!(ctl.pp.live.cpu, 90);
        assert_eq!(ctl.sp.live.cpu, 89);
        assert_eq!(ctl.clocks.rate_khz(CCI_DOMAIN), Ok(520_000));
    }

    #[test]
    fn failed_cci_downshift_keeps_sp_and_committed_cpu_vote_until_retry() {
        let mut ctl = policy();
        ctl.target(Cluster::Little, 15).unwrap();
        let old = ctl.sp.live;
        // One initial read, then three release attempts of three parks each.
        ctl.clocks.regs.mux.script(0x2e0, [Ok(LIVE_DIV); 307]);
        ctl.target(Cluster::Little, 0).unwrap();
        assert_eq!(ctl.cleanup_error, Some(HwError::Again));
        assert_eq!(ctl.current[0], 500_000);
        assert_eq!(ctl.opp_idx[0], 15);
        assert_eq!(ctl.sp.live, old);
        assert!(!ctl.faulty);
        ctl.target(Cluster::Little, 0).unwrap();
        assert_eq!(ctl.cleanup_error, None);
        assert_eq!(ctl.sp.live.cpu, 89);
    }

    #[test]
    fn immediate_caps_floor_in_between_and_release_for_every_cluster() {
        for cluster in [Cluster::Little, Cluster::Big, Cluster::Prime] {
            let mut ctl = policy();
            let table = cluster.table();
            let cl = cluster as usize;
            ctl.target(cluster, 15).unwrap();
            for i in (0..15).rev() {
                let limit = table[i + 1].khz - 1;
                assert_eq!(clamp_opp_index(cluster, 15, limit), i);
                assert_eq!(clamp_opp_index(cluster, 0, limit), 0);
                ctl.set_cap(cluster, limit as i32).unwrap();
                assert_eq!(ctl.current()[cl], table[i].khz);
                assert_eq!(ctl.opp_idx[cl], 15 - i);
                assert_eq!(ctl.clocks.rate_khz([0, 1, 4][cl]), Ok(table[i].khz));
                ctl.target(cluster, 15).unwrap();
                assert_eq!(ctl.current()[cl], table[i].khz);
            }
            ctl.set_cap(cluster, 1).unwrap();
            assert_eq!(ctl.cap(cluster), table[0].khz);
            ctl.set_cap(cluster, -1).unwrap();
            assert_eq!(ctl.cap(cluster), table[15].khz);
            assert_eq!(ctl.current()[cl], table[0].khz);
            ctl.target(cluster, 15).unwrap();
            assert_eq!(ctl.current()[cl], table[15].khz);
            assert_eq!(ctl.target(cluster, 16), Err(HwError::Invalid));
        }
    }

    #[test]
    fn cooling_restores_stock_maxima_for_both_release_values() {
        let mut ctl = policy();
        for (cluster, capped, max) in [
            (Cluster::Little, 2_000_000, 2_000_000),
            (Cluster::Big, 2_200_000, 2_600_000),
            (Cluster::Prime, 2_127_000, 2_600_000),
        ] {
            for release in [0, -1] {
                ctl.set_cap(cluster, 2_200_000).unwrap();
                assert_eq!(ctl.cap(cluster), capped);
                ctl.set_cap(cluster, release).unwrap();
                assert_eq!(ctl.cap(cluster), max);
            }
        }
    }

    #[test]
    fn failed_cap_retains_vote_without_falsely_committing_clock() {
        let mut ctl = policy();
        ctl.target(Cluster::Prime, 15).unwrap();
        ctl.clocks.regs.mux.script(0x2b0, [Ok(LIVE_DIV); 102]);
        assert_eq!(ctl.set_cap(Cluster::Prime, 950_000), Err(HwError::Again));
        assert_eq!(ctl.cap(Cluster::Prime), 921_000);
        assert_eq!(ctl.current[2], 2_600_000);
        assert_eq!(ctl.opp_idx[2], 0);
        assert!(!ctl.faulty);
        ctl.target(Cluster::Prime, 15).unwrap();
        assert_eq!(ctl.current[2], 921_000);
    }

    #[test]
    fn vgpu_w1s_w1c_preserves_cpu_enable_and_monitors_voltage() {
        let (mut bus, _) = supplies();
        bus.io.regs.insert((SP, BUCK_TOP_CON0), 4);
        assert_eq!(VgpuRail::enabled(&mut bus), Ok(false));
        VgpuRail::set_sel(&mut bus, 88).unwrap();
        bus.io.regs.insert((SP, VBUCK1_DBG0), 92);
        assert_eq!(VgpuRail::get_sel(&mut bus), Ok(88));
        VgpuRail::switch(&mut bus, true).unwrap();
        assert_eq!(VgpuRail::enabled(&mut bus), Ok(true));
        assert_eq!(VgpuRail::get_sel(&mut bus), Ok(92));
        VgpuRail::set_sel(&mut bus, 120).unwrap();
        assert_eq!(VgpuRail::get_sel(&mut bus), Ok(120));
        bus.io.freeze = true;
        assert_eq!(VgpuRail::set_sel(&mut bus, 110), Err(HwError::Io));
        assert_eq!(VgpuRail::switch(&mut bus, false), Err(HwError::Timeout));
        bus.io.freeze = false;
        VgpuRail::switch(&mut bus, false).unwrap();
        assert_eq!(bus.io.regs[&(SP, BUCK_TOP_CON0)], 4);
        assert_eq!(VgpuRail::get_sel(&mut bus), Ok(110));
    }

    #[test]
    fn vgpu_selector_limits_and_microvolt_rounding() {
        let (mut bus, _) = supplies();
        for sel in [0, 87, 121, 192, u32::MAX] {
            assert_eq!(VgpuRail::set_sel(&mut bus, sel), Err(HwError::Invalid));
        }
        assert!(bus.io.writes.is_empty());
        for sel in 88..=120 {
            let uv = (sel * UV_STEP) as i32;
            assert_eq!(VgpuRail::voltage(sel), Ok(uv as u32));
            assert_eq!(VgpuRail::selector(uv - 1, uv), Ok(sel));
        }
        for (lo, hi) in [
            (0, 549_999),
            (-1, 750_000),
            (750_001, i32::MAX),
            (600_001, 600_002),
            (i32::MAX, i32::MAX),
        ] {
            assert_eq!(VgpuRail::selector(lo, hi), Err(HwError::Invalid));
        }
    }

    #[test]
    fn first_modem_call_restores_probe_defaults_and_preserves_vrfdig_upper_bits() {
        let (mut bus, mut map) = supplies();
        for ((dbg, _), sel) in VMD1.into_iter().zip([96, 104, 121]) {
            bus.io.regs.insert((S3, dbg), sel);
        }
        map.write(VRFDIG, 0x819a).unwrap();
        let mut ctl = Dvfs::probe(clocks(), bus, map).unwrap();
        for (dbg, _) in VMD1 {
            ctl.bus.io.regs.insert((S3, dbg), 31);
        }
        ctl.pmic.write(VRFDIG, 0x42ff).unwrap();
        ctl.modem.restore(&mut ctl.bus, &mut ctl.pmic).unwrap();
        assert_eq!(
            ctl.bus.io.writes,
            [(3, 0x1449, 96), (3, 0x144d, 104), (3, 0x144f, 121)]
        );
        assert_eq!(ctl.pmic.read(VRFDIG), Ok(0x429a));
        assert!(!ModemPower::crystal_present(&mut ctl.pmic));
        ctl.pmic.write(SPAR0, 1 << 6).unwrap();
        assert!(ModemPower::crystal_present(&mut ctl.pmic));
        ctl.pmic.0 .0.script(SPAR0 as usize, [Err(HwError::Io)]);
        assert!(ModemPower::crystal_present(&mut ctl.pmic));
    }

    #[test]
    fn no_partial_modem_snapshot_or_zero_selector_writes() {
        let (mut bus, mut map) = supplies();
        map.0 .0.script(VRFDIG as usize, [Err(HwError::Io)]);
        assert!(matches!(
            ModemPower::snapshot(&mut bus, &mut map),
            Err(HwError::Io)
        ));
        let defaults = ModemPower::snapshot(&mut bus, &mut map).unwrap();
        defaults.restore(&mut bus, &mut map).unwrap();
        assert!(bus.io.writes.is_empty());
        assert!(!map.0 .0.regs.contains_key(&(VRFDIG as usize)));
    }
    #[test]
    fn trimmed_votes_keep_cci_and_both_a78_users_and_restore_without_clock_changes() {
        let mut ctl = idle_policy();
        let clusters = [Cluster::Little, Cluster::Big, Cluster::Prime];
        assert_eq!(ctl.set_trim(MAX_TRIM + 1), Err(HwError::Invalid));
        for (c, i) in clusters.into_iter().zip([12, 10, 10]) {
            ctl.target(c, i).unwrap();
        }
        let nominal = ctl.rail_selectors().unwrap();
        for level in 1..=MAX_TRIM {
            ctl.clocks.regs.pll.log.clear();
            ctl.set_trim(level).unwrap();
            assert_eq!(ctl.trim(), (level, false));
            assert!(writes(&ctl.clocks.regs.pll).is_empty());
            assert_eq!(ctl.pp.live.cpu, 120 - level);
            assert_eq!(
                ctl.sp.live.cpu,
                (117 - level).max(cci_opp(ctl.opp_idx, false).unwrap().selector)
            );
            ctl.target(Cluster::Prime, 0).unwrap();
            assert_eq!(ctl.pp.live.cpu, 115 - level);
            ctl.target(Cluster::Prime, 10).unwrap();
            ctl.set_cci_perf(true).unwrap();
            assert!(ctl.sp.live.cpu >= cci_opp(ctl.opp_idx, true).unwrap().selector);
            ctl.set_cci_perf(false).unwrap();
        }
        ctl.set_trim(0).unwrap();
        assert_eq!(ctl.rail_selectors(), Some(nominal));
        ctl.set_trim(MAX_TRIM).unwrap();
        ctl.target(Cluster::Prime, 15).unwrap();
        assert_eq!(ctl.pp.live.cpu, 142);
        ctl.target(Cluster::Big, 15).unwrap();
        ctl.target(Cluster::Prime, 1).unwrap();
        assert_eq!(ctl.pp.live.cpu, 142);
    }

    #[test]
    fn trim_refuses_boot_and_stale_rates_and_rechecks_pending_rail_before_new_pll() {
        let mut ctl = policy();
        assert_eq!(ctl.set_trim(1), Err(HwError::Again));
        assert!(ctl.bus.io.writes.is_empty());
        let mut ctl = idle_policy();
        ctl.clocks
            .regs
            .pll
            .regs
            .insert(DOMAINS[2].0, encode_pcw(2, BIG[5].khz).unwrap());
        assert_eq!(ctl.set_trim(1), Err(HwError::Io));
        assert!(ctl.faulty && ctl.settled_cci.is_none());
        assert_eq!(ctl.pp.live.cpu, CPU_CEILING);
        let mut ctl = idle_policy();
        ctl.target(Cluster::Little, 12).unwrap();
        ctl.target(Cluster::Big, 10).unwrap();
        ctl.clocks.regs.pll.log.clear();
        // Fail PP after SP has already been lowered. Recovery is retried
        // before another CPU or CCI operation may change even one clock.
        let reg = A78.sram_monitor as usize;
        let value = ctl.pmic.read(A78.sram_monitor).unwrap();
        ctl.pmic.0 .0.script(
            reg,
            [
                Ok(value),
                Err(HwError::Busy),
                Err(HwError::Busy),
                Err(HwError::Busy),
            ],
        );
        assert_eq!(ctl.set_trim(3), Err(HwError::Busy));
        assert_eq!(ctl.rail_selectors(), None);
        assert!(ctl.trim().1);
        assert!(ctl.target(Cluster::Prime, 11).is_err());
        assert!(writes(&ctl.clocks.regs.pll).is_empty());
        ctl.target(Cluster::Prime, 11).unwrap();
        assert_eq!(ctl.trim(), (0, false));
        assert_eq!(ctl.pp.live.cpu, PRIME[11].selector);
        assert!(ctl.sp.live.cpu >= LITTLE[12].selector);
    }

    #[test]
    fn runtime_sram_floor_rise_uses_five_writes_for_pp_90_to_142() {
        let mut ctl = idle_policy();
        ctl.pp
            .move_to(&mut ctl.bus, &mut ctl.pmic, 142, false)
            .unwrap();
        let steps = ctl
            .pmic
            .0
             .0
            .log
            .iter()
            .filter_map(|entry| match entry {
                Access::Write(reg, value) if *reg == A78.sram_elr as usize => {
                    Some((value & 0x7f) as u8 + SRAM_ZERO)
                }
                _ => None,
            })
            .collect::<Vec<_>>();
        assert_eq!(steps, [126, 134, 142, 150, 158]);
        assert_eq!(
            ctl.pp.live,
            Rails {
                cpu: 142,
                sram: 158
            }
        );
    }

    #[test]
    fn voltage_profile_never_drops_a78_boost_or_inverts_an_opp() {
        for c in [Cluster::Little, Cluster::Big, Cluster::Prime] {
            for level in 0..=MAX_TRIM {
                let mut last = 0;
                for (i, opp) in c.table().iter().enumerate() {
                    let v = curve::vote(opp.selector, level);
                    assert!(v >= last && (CPU_MIN..=opp.selector).contains(&v));
                    assert!(opp.selector - v <= level);
                    assert_eq!(
                        nominal_selector(c, i),
                        opp.selector - u8::from(opp.selector != CPU_CEILING)
                    );
                    if opp.khz == 2_600_000 {
                        assert_eq!(v, CPU_CEILING);
                    }
                    last = v;
                }
            }
        }
        for (old, low, hi, expected) in [
            (0, 29_999, 40_000, 0),
            (0, 30_000, 70_000, 4),
            (4, 28_000, 72_000, 1),
            (4, 30_000, 74_999, 4),
            (4, 32_000, 75_000, 1),
            (1, 32_000, 70_001, 1),
            (1, 32_000, 80_000, 0),
            (4, 25_000, 45_000, 0),
            (1, 41_000, 40_000, 0),
            (4, i32::MIN, i32::MIN, 0),
        ] {
            assert_eq!(thermal_trim(4, old, low, hi), expected);
        }
    }

    #[test]
    fn sustained_only_after_parallel_work_and_never_relaxes_external_limits() {
        let mut ctl = idle_policy();
        let c = Cluster::Big;
        for _ in 0..50 {
            assert!(!ctl.sustained(200, Some(88_000)));
        }
        for _ in 0..4 {
            assert!(!ctl.sustained(399, Some(88_000)));
        }
        assert!(ctl.sustained(300, Some(75_000)));
        assert_eq!(ctl.limits(c, 437000, 2600000), (437000, 1740000));
        assert_eq!(ctl.limits(c, 2200000, 2600000), (2200000, 2200000));
        assert!(!ctl.sustained(240, Some(70_000)));
        assert!(ctl.sustained(300, Some(85_000)));
        assert_eq!(ctl.sustained_limit(c), 1_740_000);
        assert_eq!(ctl.sustained_limit(Cluster::Little), 1_625_000);
        assert_eq!(ctl.sustained_limit(Cluster::Prime), 1_820_000);
        ctl.set_cap(c, 1451000).unwrap();
        assert_eq!(ctl.limits(c, 2200000, 2600000), (1451000, 1451000));
        assert!(ctl.sustained(400, None));
        assert_eq!(ctl.sustained_limit(c), 2600000);
        assert_eq!(ctl.limits(c, 437000, 2600000), (437000, 1451000));
        let sample = IdleSample {
            wall: 1_000_000,
            idle: 800_000,
        };
        assert_eq!(sample.busy_percent(1_200_000, 850_000), Some(75));
        for (w, i) in [
            (1_000_000, 800_000),
            (1_200_000, 799_999),
            (1_800_000, 1_200_000),
        ] {
            assert_eq!(sample.busy_percent(w, i), None);
        }
    }

    #[test]
    fn vgpu_check_needs_enabled_da_and_programmed_values_on_both_supplies() {
        let (mut bus, mut map) = supplies();
        bus.io.regs.insert((SP, VBUCK1_DBG4), 1);
        bus.io.regs.insert((SP, VBUCK1_DBG0), 100);
        bus.io.regs.insert((SP, ELR0), 100);
        for (reg, value) in [(0x1f0c, 1), (0x1f10, 40 << 8), (0x1b48, 40)] {
            map.write(reg, value).unwrap();
        }
        assert_eq!(VgpuRail::verify(&mut bus, &mut map, 625000, 750000), Ok(()));
        for reg in [VBUCK1_DBG0, VBUCK1_DBG4, ELR0] {
            let old = bus.io.regs.insert((SP, reg), 0).unwrap();
            assert_eq!(
                VgpuRail::verify(&mut bus, &mut map, 625000, 750000),
                Err(HwError::Range)
            );
            bus.io.regs.insert((SP, reg), old);
        }
        for reg in [0x1f0c, 0x1f10, 0x1b48] {
            let old = map.read(reg).unwrap();
            map.write(reg, 0).unwrap();
            assert_eq!(
                VgpuRail::verify(&mut bus, &mut map, 625000, 750000),
                Err(HwError::Range)
            );
            map.write(reg, old).unwrap();
        }
        assert_eq!(
            VgpuRail::verify(&mut bus, &mut map, 625001, 750000),
            Err(HwError::Invalid)
        );
        assert_eq!(
            VgpuRail::verify(&mut bus, &mut map, 625000, 743750),
            Err(HwError::Invalid)
        );
        assert!(bus.io.writes.is_empty());
    }

    #[test]
    fn vgpu_settle_uses_slew_only_with_valid_start_and_never_accepts_a_frozen_da() {
        let (mut bus, _) = supplies();
        let start = bus.delay.elapsed_us;
        VgpuRail::set_sel(&mut bus, 90).unwrap();
        assert_eq!(bus.delay.elapsed_us - start, 142);
        bus.io.regs.insert((SP, VBUCK1_DBG4), 1);
        bus.io.regs.insert((SP, VBUCK1_DBG0), 0);
        for (sel, wait) in [(88, 142), (120, 27), (88, 51), (89, 12)] {
            let start = bus.delay.elapsed_us;
            VgpuRail::set_sel(&mut bus, sel).unwrap();
            assert_eq!(bus.delay.elapsed_us - start, wait);
        }
        bus.io.freeze = true;
        let start = bus.delay.elapsed_us;
        assert_eq!(VgpuRail::set_sel(&mut bus, 108), Err(HwError::Io));
        assert_eq!(bus.delay.elapsed_us - start, 142);
    }
    #[test]
    fn stale_cci_or_peer_clock_quarantines_both_votes_until_reprobe() {
        for cci in [false, true] {
            let mut ctl = idle_policy();
            ctl.set_trim(1).unwrap();
            if cci {
                ctl.clocks.retune(CCI_DOMAIN, 770000).unwrap();
            } else {
                ctl.clocks.retune_a78(1..=3, 2200000).unwrap();
            }
            assert_eq!(ctl.set_trim(2), Err(HwError::Io));
            assert_eq!(ctl.settled_cci, None);
            assert!(ctl.faulty);
            assert_eq!(ctl.trim(), (0, false));
            let before = ctl.rail_selectors().unwrap();
            assert_eq!(before, [136, 152, 142, 158]);
            ctl.set_trim(0).unwrap();
            assert_eq!(ctl.target(Cluster::Little, 0), Err(HwError::Io));
            assert_eq!(ctl.set_cci_perf(false), Err(HwError::Io));
            assert_eq!(ctl.rail_selectors(), Some(before));
        }
    }

    #[test]
    fn recovery_accepts_only_exact_confirmed_endpoints_of_timed_out_writes() {
        let mut ctl = idle_policy();
        ctl.target(Cluster::Little, 12).unwrap();
        ctl.bus.io.timeout_after_write = true;
        assert_eq!(ctl.set_trim(3), Err(HwError::Timeout));
        assert_eq!(ctl.trim(), (0, false));
        assert_eq!(
            ctl.sp.live,
            Rails {
                cpu: 117,
                sram: 133
            }
        );
        assert_eq!(ctl.bus.io.regs[&(SP, A55_CCI.monitor)], 117);
        assert!(!ctl.pending());

        ctl.sp.pending = Some(ctl.sp.live);
        ctl.sp.alternate = Some(Rails {
            cpu: 114,
            sram: 133,
        });
        ctl.bus.io.regs.insert((SP, A55_CCI.elr), 115);
        ctl.bus.io.regs.insert((SP, A55_CCI.monitor), 115);
        let n = ctl.bus.io.writes.len();
        assert_eq!(ctl.finish_pending(), Err(HwError::Range));
        assert!(ctl.pending());
        assert_eq!(ctl.bus.io.writes.len(), n);
    }

    #[test]
    fn unconfirmed_rail_and_cci_release_drained_even_without_a_new_cpu_request() {
        let mut ctl = idle_policy();
        ctl.pmic
            .0
             .0
            .script(A78.sram_monitor as usize, [Ok(40 << 8), Err(HwError::Busy)]);
        assert_eq!(ctl.target(Cluster::Big, 15), Err(HwError::Again));
        assert!(ctl.pending());
        ctl.finish_pending().unwrap();
        assert!(!ctl.pending());
        assert_eq!(ctl.rail_selectors(), Some([89, 120, 90, 120]));

        ctl.target(Cluster::Prime, 15).unwrap();
        ctl.set_trim(1).unwrap();
        ctl.clocks.regs.mux.script(0x2e0, [Ok(LIVE_DIV); 307]);
        ctl.target(Cluster::Prime, 0).unwrap();
        assert_eq!(ctl.cleanup_error, Some(HwError::Again));
        ctl.set_trim(0).unwrap();
        assert!(ctl.pending());
        ctl.finish_pending().unwrap();
        assert!(!ctl.pending());
        assert_eq!(ctl.settled_cci, Some(520_000));
        assert_eq!(ctl.rail_selectors(), Some([89, 120, 90, 120]));
    }

    #[test]
    fn thermal_cap_survives_expiry_recovery_failure_and_non_opp_floor() {
        let mut ctl = idle_policy();
        ctl.target(Cluster::Big, 10).unwrap();
        ctl.set_trim(1).unwrap();
        ctl.record_cap(Cluster::Big, 1_451_000).unwrap();
        ctl.bus.io.busy = 51;
        assert_eq!(ctl.set_trim(0), Err(HwError::Busy));
        assert!(ctl.above_cap() && ctl.pending());
        assert_eq!(ctl.limits(Cluster::Big, 0, u32::MAX).1, 1_451_000);
        ctl.enforce_cap(Cluster::Big).unwrap();
        assert!(!ctl.above_cap());
        ctl.target(Cluster::Big, 15).unwrap();
        assert_eq!(ctl.current[1], 1_451_000);
        ctl.set_cap(Cluster::Big, -1).unwrap();
        for _ in 0..5 {
            ctl.sustained(350, Some(76_000));
        }
        ctl.set_ppm(Cluster::Big, false, 1_900_000).unwrap();
        let (lo, hi) = ctl.limits(Cluster::Big, 437_000, 2_600_000);
        assert!(lo <= 1_985_000 && hi == 1_985_000);
    }

    #[test]
    fn pmif_only_discards_late_data_from_its_own_read() {
        let mut bus = PmifBus::new(MockMmio::default(), MockDelay::default());
        bus.io.regs.insert(STA, WAIT_VLD_CLR);
        assert_eq!(bus.read(SP, ELR0), Err(HwError::Busy));
        assert!(writes(&bus.io).is_empty());
        bus.io.regs.insert(STA, 0);
        assert_eq!(bus.read(SP, ELR0), Err(HwError::Timeout));
        bus.io.regs.insert(STA, WAIT_VLD_CLR);
        assert_eq!(bus.write(PP, ELR0, 100), Err(HwError::Busy));
        assert_eq!(writes(&bus.io), [(ACC, 0xc7001449), (VLD_CLR, 1)]);
        bus.io.script(STA, [Ok(0), Ok(12), Ok(0)]);
        bus.io.regs.insert(RDATA, 99);
        assert_eq!(bus.read(PP, ELR0), Ok(99));
    }

    #[test]
    fn unconfirmed_gpu_enable_never_reports_its_programmed_selector_as_live() {
        let (mut bus, _) = supplies();
        bus.io.regs.insert((SP, BUCK_TOP_CON0), 1);
        bus.io.regs.insert((SP, ELR0), 106);
        assert_eq!(VgpuRail::enabled(&mut bus), Err(HwError::Again));
        assert_eq!(VgpuRail::get_sel(&mut bus), Err(HwError::Again));
        assert_eq!(VgpuRail::set_sel(&mut bus, 100), Err(HwError::Again));
        assert!(bus.io.writes.is_empty());
    }

    #[test]
    fn probe_retires_its_own_late_read_before_retry() {
        let (mut bus, map) = supplies();
        bus.io.defer_one_read = true;
        let ctl = Dvfs::probe(clocks(), bus, map).unwrap();
        assert!(!ctl.bus.io.valid && !ctl.bus.read_outstanding);
        assert_eq!(ctl.current, [1_791_000, 730_000, 730_000]);
    }

    #[test]
    fn late_rail_feedback_cannot_poison_a_thermal_downshift() {
        for read in [false, true] {
            let mut ctl = idle_policy();
            ctl.target(Cluster::Big, 15).unwrap();
            ctl.bus.io.defer_one_read = read;
            ctl.bus.io.timeout_after_write = !read;
            if read {
                assert_eq!(ctl.set_cap(Cluster::Big, 1_451_000), Err(HwError::Timeout));
                assert!(ctl.above_cap());
                assert_eq!(ctl.finish_pending(), Err(HwError::Busy));
            } else {
                assert_eq!(ctl.target(Cluster::Little, 15), Err(HwError::Timeout));
                ctl.record_cap(Cluster::Big, 1_451_000).unwrap();
            }
            assert!(!ctl.faulty && ctl.pending());
            ctl.finish_pending().unwrap();
            ctl.enforce_cap(Cluster::Big).unwrap();
            assert_eq!(ctl.current[1], 1_451_000);
            assert!(!ctl.above_cap() && !ctl.pending());
        }
    }

    #[test]
    fn failed_idle_release_retries_cci_and_both_supplies() {
        let mut ctl = idle_policy();
        ctl.target(Cluster::Prime, 15).unwrap();
        ctl.bus.io.timeout_after_write = true;
        ctl.target(Cluster::Prime, 0).unwrap();
        assert_eq!(ctl.cleanup_error, Some(HwError::Timeout));
        assert!(!ctl.faulty && ctl.pending());
        ctl.finish_pending().unwrap();
        assert_eq!(ctl.rail_selectors(), Some([89, 120, 90, 120]));
        assert_eq!(ctl.clocks.rate_khz(CCI_DOMAIN), Ok(520000));
        assert!(!ctl.pending());
    }

    #[test]
    fn recheck_peer_before_release_even_when_the_active_trim_has_not_changed() {
        let mut ctl = idle_policy();
        ctl.target(Cluster::Prime, 15).unwrap();
        ctl.set_trim(1).unwrap();
        ctl.clocks.retune_a78(1..=3, 2_200_000).unwrap();
        ctl.target(Cluster::Prime, 0).unwrap();
        assert_eq!(ctl.cleanup_error, Some(HwError::Io));
        assert!(ctl.faulty && ctl.settled_cci.is_none());
        assert_eq!(ctl.pp.live.cpu, CPU_CEILING);
    }

    #[test]
    fn shared_rail_plateaus_retain_the_lower_vote_through_hysteresis() {
        let mut budget = Sustained::default();
        let limits =
            |s: &Sustained| [Cluster::Little, Cluster::Big, Cluster::Prime].map(|c| s.limit(c));
        for _ in 0..4 {
            assert!(!budget.update(395, Some(68_000)));
            assert_eq!(limits(&budget), [2_000_000, 2_600_000, 2_600_000]);
        }
        for (busy, mc, rates) in [
            (390, 74_999, [2_000_000, 1_740_000, 1_820_000]),
            (391, 75_000, [1_800_000, 1_740_000, 1_820_000]),
            (391, 79_999, [1_800_000, 1_740_000, 1_820_000]),
            (392, 80_000, [1_625_000, 1_740_000, 1_820_000]),
            (225, 70_000, [1_625_000, 1_740_000, 1_820_000]),
            (330, 69_999, [1_800_000, 1_740_000, 1_820_000]),
            (370, 65_000, [1_800_000, 1_740_000, 1_820_000]),
            (370, 64_999, [2_000_000, 1_740_000, 1_820_000]),
            (224, 85_000, [2_000_000, 2_600_000, 2_600_000]),
        ] {
            budget.update(busy, Some(mc));
            assert_eq!(limits(&budget), rates);
        }
        assert_eq!(BIG[9].selector, PRIME[8].selector);
        assert_eq!(BIG[9].selector, 110);
        for (little, khz) in [(0, 1_021_000), (1, 949_000), (3, 949_000)] {
            assert_eq!(cci_opp([little, 6, 7], false).unwrap().khz, khz);
        }
    }

    #[test]
    fn first_parallel_heat_spike_does_not_reboost_shared_a78_rail() {
        let mut budget = Sustained::default();
        for _ in 0..4 {
            assert!(!budget.update(400, Some(78_000)));
        }
        assert!(budget.update(400, Some(80_200)));
        for mc in [72_900, 74_800, 72_600, 76_200, 79_999, 80_500] {
            assert!(!budget.update(380, Some(mc)));
            assert_eq!(budget.limit(Cluster::Little), 1_625_000);
            assert_eq!(budget.limit(Cluster::Big), 1_740_000);
            assert_eq!(budget.limit(Cluster::Prime), 1_820_000);
        }
        assert!(budget.update(400, None));
        assert_eq!(budget.limit(Cluster::Prime), 2_600_000);
        assert!(!budget.update(400, Some(85_000)));
        assert_eq!(budget.limit(Cluster::Big), 2_600_000);
    }

    #[test]
    fn lost_gpu_enable_completion_requires_both_requested_and_live_state() {
        let (mut bus, _) = supplies();
        bus.io.regs.insert((SP, BUCK_TOP_CON0), 4);
        for on in [true, false, false, true] {
            bus.io.timeout_after_write = true;
            VgpuRail::switch(&mut bus, on).unwrap();
            assert_eq!(VgpuRail::enabled(&mut bus), Ok(on));
            assert_eq!(bus.io.regs[&(SP, BUCK_TOP_CON0)], 4 | u8::from(on));
        }
        bus.io.freeze = true;
        bus.io.timeout_after_write = true;
        assert_eq!(VgpuRail::switch(&mut bus, false), Err(HwError::Timeout));
        bus.io.regs.insert((SP, VBUCK1_DBG4), 0);
        assert_eq!(VgpuRail::switch(&mut bus, false), Err(HwError::Timeout));
        assert_eq!(VgpuRail::enabled(&mut bus), Err(HwError::Again));
    }
}
