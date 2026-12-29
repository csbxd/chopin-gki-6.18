// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 Mali-G77 power islands, VGPU sequencing and MFGPLL frequency hopping.
#![forbid(unsafe_code)]

use crate::hw_traits::{Delay, HwError, HwResult, Mmio};

/// Regulator operations. Voltage units are microvolts.
pub trait Supply {
    /// Request an exact voltage.
    fn set_uv(&mut self, uv: u32) -> HwResult;
    /// Reapply the last accepted request if the regulator core coalesced it.
    fn sync_uv(&mut self) -> HwResult;
    /// Read back the buck voltage.
    fn uv(&mut self) -> HwResult<u32>;
    /// Take a regulator enable reference.
    fn enable(&mut self) -> HwResult;
    /// Drop the matching enable reference.
    fn disable(&mut self) -> HwResult;
    /// Check for a live bootloader rail or an incomplete enable.
    fn enabled(&mut self) -> HwResult<bool>;
    /// Check both physical enables and DA feedback, not just the requested
    /// selectors. Called on the VGPU handle only with both supplies enabled.
    fn verify_pair(&mut self, gpu_uv: u32, sram_uv: u32) -> HwResult;
}

const STEP_UV: u32 = 6_250;

/// Number of selector steps below the measured OPP table. Zero is nominal.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Trim(u8);

impl Trim {
    /// Maximum lab trial, still bounded by the 550 mV hardware floor.
    pub const MAX_STEPS: i32 = 6;

    /// The original segment-1 curve.
    pub const NOMINAL: Self = Self(0);

    /// Reject out-of-range lab requests, including negative and wrapped ones.
    pub fn new(steps: i32) -> HwResult<Self> {
        match steps {
            0..=Self::MAX_STEPS => Ok(Self(steps as u8)),
            _ => Err(HwError::Range),
        }
    }

    /// Requested step count. The 550 mV floor may limit the actual reduction.
    pub fn steps(self) -> u8 {
        self.0
    }
}

/// Per-device eligibility. Times use CLOCK_BOOTTIME so suspend ages both
/// the temperature sample and the lab lease. The caller serializes updates.
#[derive(Default)]
pub struct TrimWindow {
    generation: u64,
    request: Trim,
    deadline: u64,
    sample: Option<(u64, [i32; 2])>,
    warm: bool,
}

impl TrimWindow {
    /// Start with a nominal curve until a new dual-sensor sample arrives.
    pub fn new(request: Trim, deadline_ms: u64) -> Self {
        Self {
            request,
            deadline: deadline_ms,
            ..Self::default()
        }
    }

    /// Capture under the controller lock before dropping it to read LVTS.
    pub fn generation(&self) -> u64 {
        self.generation
    }

    /// Drop both the previous sample and any in-flight reading. Two power
    /// transitions or request changes may have the same millisecond stamp.
    pub fn invalidate(&mut self) {
        self.generation = self.generation.wrapping_add(1);
        self.sample = None;
        self.warm = false;
    }

    /// A new lease always starts with the original curve.
    pub fn replace(&mut self, request: Trim, deadline_ms: u64) {
        self.invalidate();
        self.request = request;
        self.deadline = deadline_ms;
    }

    /// Accept only readings obtained in this lease and power cycle.
    pub fn observe(&mut self, generation: u64, at: u64, temps: Option<[i32; 2]>) -> bool {
        if self.generation != generation {
            return false;
        }
        // A failed read is a new observation too. Invalidate a writer
        // that obtained both temperatures before this commit, even if
        // CLOCK_BOOTTIME still has the same millisecond value.
        self.generation = self.generation.wrapping_add(1);
        self.sample(at, temps);
        true
    }

    /// Remaining request lifetime, including time spent powered down.
    pub fn remaining_ms(&self, now: u64) -> u64 {
        if self.request == Trim::NOMINAL {
            0
        } else {
            self.deadline.saturating_sub(now)
        }
    }

    /// Last fresh sample in millidegrees Celsius, independent of eligibility.
    pub fn temperatures(&self, now: u64) -> Option<[i32; 2]> {
        self.sample
            .and_then(|(at, pair)| (now.checked_sub(at)? <= 500).then_some(pair))
    }

    /// Both GPU sensors must be in range. EEMGPU starts cold compensation
    /// at 25 C and treats 85 C as hot. Exit early on the hot side and
    /// require 5 C of hysteresis before re-entering at either boundary.
    fn sample(&mut self, at: u64, temps: Option<[i32; 2]>) {
        let warm = self.warm && self.temperatures(at).is_some();
        let allowed = if warm { 25_001..75_000 } else { 30_000..70_001 };
        self.warm = temps.is_some_and(|pair| pair.iter().all(|mc| allowed.contains(mc)));
        self.sample = temps.map(|pair| (at, pair));
    }

    /// Request before the temperature interlock.
    pub fn requested(&self, now: u64) -> Trim {
        if self.remaining_ms(now) == 0 {
            Trim::NOMINAL
        } else {
            self.request
        }
    }

    /// Only recent, valid measurements can permit a lower voltage.
    pub fn allowed(&self, now: u64) -> Trim {
        if self.warm && self.temperatures(now).is_some() {
            self.requested(now)
        } else {
            Trim::NOMINAL
        }
    }
}

#[derive(Clone, Copy)]
enum Curve {
    Active(Trim),
    // Unknown clocks require the full 750 mV handoff voltage.
    Restoring(HwError, u32),
    Disabled(HwError),
}

#[derive(PartialEq, Eq)]
enum Power {
    Off,
    // Both SPM status words confirmed off, but the regulator core may
    // still own a reference after a failed W1C transaction.
    RailsPending,
    // A partially acknowledged start or stop. Neither assume that MFGCFG
    // is accessible nor release a rail underneath an outstanding island.
    Partial,
    Running,
    // A failed hop may complete late. Re-park before lowering VGPU.
    Unconfirmed,
    // Last put consumed. No domain write has started. A fresh PM get
    // supersedes the deferred stop while holding the controller lock.
    StopPending,
}

#[derive(Clone, Copy)]
struct Opp {
    khz: u32,
    uv: u32,
    pos: u32,
}

impl Opp {
    const fn new(khz: u32, uv: u32, pos: u32) -> Self {
        Self { khz, uv, pos }
    }

    fn pcw(self) -> u32 {
        // The only dividers in the segment-1 table are /4 and /8.
        let scale = if self.pos == 3 { 1 << 17 } else { 1 << 16 };
        ((u64::from(self.khz) * scale + 13000) / 26000) as u32
    }

    fn voltage(self, trim: Trim) -> u32 {
        self.uv
            .saturating_sub(u32::from(trim.0) * STEP_UV)
            .max(OPPS[0].uv)
    }
}

// Segment 1, gpufreq_opp_dump. The divider boundary is between 370 and 390 MHz.
const OPPS: [Opp; 33] = [
    Opp::new(350000, 550000, 3),
    Opp::new(370000, 556250, 3),
    Opp::new(390000, 556250, 2),
    Opp::new(410000, 562500, 2),
    Opp::new(431000, 568750, 2),
    Opp::new(451000, 575000, 2),
    Opp::new(471000, 575000, 2),
    Opp::new(492000, 581250, 2),
    Opp::new(512000, 581250, 2),
    Opp::new(532000, 587500, 2),
    Opp::new(553000, 587500, 2),
    Opp::new(573000, 593750, 2),
    Opp::new(593000, 593750, 2),
    Opp::new(614000, 600000, 2),
    Opp::new(634000, 600000, 2),
    Opp::new(654000, 606250, 2),
    Opp::new(675000, 606250, 2),
    Opp::new(685000, 612500, 2),
    Opp::new(695000, 618750, 2),
    Opp::new(705000, 625000, 2),
    Opp::new(715000, 625000, 2),
    Opp::new(725000, 631250, 2),
    Opp::new(735000, 631250, 2),
    Opp::new(745000, 631250, 2),
    Opp::new(755000, 637500, 2),
    Opp::new(765000, 643750, 2),
    Opp::new(775000, 643750, 2),
    Opp::new(785000, 650000, 2),
    Opp::new(795000, 650000, 2),
    Opp::new(805000, 650000, 2),
    Opp::new(815000, 656250, 2),
    Opp::new(825000, 662500, 2),
    Opp::new(836000, 662500, 2),
];

fn find(hz: usize) -> Opp {
    let khz = hz.saturating_add(500) / 1000;
    OPPS.iter()
        .copied()
        .find(|o| o.khz as usize >= khz)
        .unwrap_or(OPPS[32])
}

/// CCF requests are in Hz. Round up to a supported operating point.
pub fn round_rate(hz: usize) -> usize {
    find(hz).khz as usize * 1000
}

const MUX_UPDATE: usize = 4;
const MUX_CFG: usize = 0x60;
struct SetClrGate {
    set: usize,
    clr: usize,
    mask: u32,
}

impl SetClrGate {
    fn gate(&self, io: &mut impl Mmio) -> HwResult {
        io.write32(self.set, self.mask)
    }

    fn ungate(&self, io: &mut impl Mmio) -> HwResult {
        io.write32(self.clr, self.mask)
    }
}

const HF_FMFG_CK: SetClrGate = SetClrGate {
    set: 0x64,
    clr: 0x68,
    mask: PDN,
};
// Clear the parent selector in the same W1C transaction as PDN.
const MUX_RESET: SetClrGate = SetClrGate {
    mask: SEL | PDN,
    ..HF_FMFG_CK
};
const SEL: u32 = 3 << 8;
const PDN: u32 = 1 << 15;
const PLL: u32 = 1 << 8;
const PARK: u32 = 3 << 8;
const UPDATE: u32 = 1 << 21;
const C0: usize = 0x268;
const C1: usize = 0x26c;
const C3: usize = 0x274;
const PCW: u32 = (1 << 22) - 1;
const POS: u32 = 7 << 24;
const TRIGGER: u32 = 1 << 31;
const FHCTL_HP_EN: usize = 0;
const ID: u32 = 1 << 6;
const CFG: usize = 0xb4;
const DDS: usize = 0xbc;
const DVFS: usize = 0xc0;
const MON: usize = 0xc4;

const PWR: usize = 0x308;
const STATUS: usize = 0x16c;
const STATUS2: usize = 0x170;
const RST: u32 = 1;
const ISO: u32 = 2;
const ON: u32 = 4;
const ON2: u32 = 8;
const CLK_DIS: u32 = 16;
const SRAM_PDN: u32 = 1 << 8;
const SRAM_ACK: u32 = 1 << 12;
const DOMAINS: usize = 7;
const SRAM_UV: u32 = 750000;

// MFG1: (SET, CLR, ACK, mask). Release stage 2 before stage 1.
const FENCES: [(usize, usize, usize, u32); 5] = [
    (0x2a8, 0x2ac, 0x258, 7 << 19),
    (0x714, 0x718, 0x724, 3 << 5),
    (0x2a0, 0x2a4, 0x228, 3 << 21),
    (0x714, 0x718, 0x724, 1 << 7),
    (0xbb8, 0xbbc, 0xbc4, (1 << 19) | (1 << 17)),
];

/// Independent MMIO regions from the board platform device.
pub struct Banks<M> {
    /// MFGCFG.
    pub base: M,
    /// SPM.
    pub spm: M,
    /// INFRACFG_AO bus protection.
    pub infra: M,
    /// TOPCKGEN.
    pub top: M,
    /// APMIXEDSYS.
    pub ap: M,
    /// FHCTL v2.
    pub fh: M,
}

/// Single GPU provider. The caller serializes all transitions.
pub struct Mfg<M, R, D> {
    io: Banks<M>,
    gpu: R,
    sram: R,
    delay: D,
    target: Opp,
    curve: Curve,
    uv: u32,
    users: u32,
    power: Power,
    gpu_on: bool,
    sram_on: bool,
    first_boot: bool,
}

impl<M: Mmio, R: Supply, D: Delay> Mfg<M, R, D> {
    /// Start with no regulator references; LK may have left the domain live.
    pub fn new(io: Banks<M>, gpu: R, sram: R, delay: D) -> Self {
        Self {
            io,
            gpu,
            sram,
            delay,
            target: OPPS[0],
            curve: Curve::Active(Trim::NOMINAL),
            uv: 0,
            users: 0,
            power: Power::Off,
            gpu_on: false,
            sram_on: false,
            first_boot: true,
        }
    }

    /// CCF caches recalc_rate even when its set_rate callback failed. Never
    /// let that cache suppress the retry of an unconfirmed clock or rail.
    /// Off-state votes remain valid, to be applied at the next PM get.
    pub fn ccf_khz(&self) -> u32 {
        match self.power {
            Power::RailsPending | Power::Partial | Power::Unconfirmed | Power::StopPending => 0,
            Power::Running if self.restoring() || self.uv == 0 => 0,
            _ => self.target.khz,
        }
    }

    /// Live frequency and voltage for the lockless Mali counters.
    pub fn live(&self) -> (u32, u32) {
        match self.power {
            Power::Off | Power::RailsPending => (0, 0),
            Power::Partial | Power::Unconfirmed | Power::StopPending => (0, self.uv),
            Power::Running => (self.target.khz, self.uv),
        }
    }

    /// Only a successful PM get permits a new trial.
    pub fn in_use(&self) -> bool {
        self.users != 0 && self.power == Power::Running
    }

    /// Nominal voltage before any bounded reduction.
    pub fn nominal_uv(&self) -> u32 {
        self.target.uv
    }

    /// Confirmed operating curve. A failed trial remains disabled until rebind.
    pub fn trim(&self) -> Trim {
        match self.curve {
            Curve::Active(trim) => trim,
            _ => Trim::NOMINAL,
        }
    }

    /// First trial fault, retained even after a successful voltage recovery.
    pub fn fault(&self) -> Option<HwError> {
        match self.curve {
            Curve::Active(_) => None,
            Curve::Disabled(err) | Curve::Restoring(err, _) => Some(err),
        }
    }

    /// Retry a live recovery before any new transition. A fully powered-down
    /// rail keeps its pending recovery for resume without scheduling a wake.
    pub fn restoring(&self) -> bool {
        self.gpu_on
            && self.power != Power::RailsPending
            && matches!(self.curve, Curve::Restoring(_, _))
    }

    /// Check the live clock and both PMICs on demand. Never access an off island.
    pub fn verify_live(&mut self) -> HwResult {
        if !self.in_use() {
            return Err(HwError::Busy);
        }
        if self.trim() != Trim::NOMINAL {
            // Latch a live feedback failure even if detected between polls.
            return self.tune(self.trim());
        }
        self.check_trial_clock()?;
        self.gpu.verify_pair(self.uv, SRAM_UV)
    }

    fn mux(&mut self, parent: u32) -> HwResult {
        let top = &mut self.io.top;
        MUX_RESET.ungate(top)?;
        top.write32(HF_FMFG_CK.set, parent)?;
        top.write32(MUX_UPDATE, UPDATE)?;
        self.delay.delay_us(1);
        top.poll_until(MUX_CFG, SEL | PDN, parent, 1, 101, &mut self.delay)?;
        Ok(())
    }

    fn pll_power(&mut self, on: bool) -> HwResult {
        let ap = &mut self.io.ap;
        if on {
            ap.update32(C3, 1, 1)?;
            self.delay.delay_us(1);
            ap.update32(C3, 2, 0)?;
            self.delay.delay_us(1);
            ap.update32(C0, 1, 1)?;
            self.delay.delay_us(20);
        } else {
            self.io.fh.update32(FHCTL_HP_EN, ID, 0)?;
            ap.update32(C0, 1, 0)?;
            ap.update32(C3, 2, 2)?;
            ap.update32(C3, 1, 0)?;
        }
        for left in (0..=100).rev() {
            if ap.read32(C0)? & 1 == u32::from(on) && ap.read32(C3)? & 3 == if on { 1 } else { 2 } {
                return Ok(());
            }
            if left != 0 {
                self.delay.delay_us(1);
            }
        }
        Err(HwError::Timeout)
    }

    fn init_hopper(&mut self) -> HwResult {
        let f = &mut self.io.fh;
        f.update32(FHCTL_HP_EN, ID, 0)?;
        f.update32(8, ID, ID)?;
        f.update32(12, ID, 0)?;
        f.update32(12, ID, ID)?;
        for reg in [CFG, DDS, DVFS] {
            f.write32(reg, 0)?;
        }
        f.write32(0x10, 0x0600_3c97)?;
        f.write32(0x14, 0x0600_3c97)
    }

    // While FHCTL owns the DDS, C1 retains only the live divider and flags.
    fn live_con1(&mut self) -> HwResult<u32> {
        let c = self.io.ap.read32(C1)?;
        if self.io.fh.read32(FHCTL_HP_EN)? & ID != 0 {
            return Ok((c & !PCW) | (self.io.fh.read32(MON)? & PCW));
        }
        Ok(c)
    }

    fn pll_matches(&mut self, opp: Opp) -> HwResult<bool> {
        Ok(self.io.ap.read32(C0)? & 1 != 0
            && self.live_con1()? & (PCW | POS) == (opp.pos << 24) | opp.pcw())
    }

    fn verify_clock(&mut self, opp: Opp) -> HwResult {
        if self.io.top.read32(MUX_CFG)? & (SEL | PDN) != PLL
            || self.io.ap.read32(C3)? & 3 != 1
            || !self.pll_matches(opp)?
        {
            return Err(HwError::Io);
        }
        Ok(())
    }

    fn check_trial_clock(&mut self) -> HwResult {
        self.verify_clock(self.target).inspect_err(|&err| {
            // An unsolicited mux or DDS change invalidates even the original
            // voltage assumption. Cover the full board range until re-park.
            self.power = Power::Unconfirmed;
            self.fail_trim(err, SRAM_UV);
        })
    }

    #[cfg(test)]
    fn read_khz(&mut self) -> HwResult<u32> {
        let c = self.live_con1()?;
        let pos = (c & POS) >> 24;
        if pos > 4 || self.io.ap.read32(C0)? & 1 == 0 {
            return Ok(0);
        }
        let khz = (u64::from(c & PCW) * 26000) >> (14 + pos);
        Ok(((khz + 500) / 1000 * 1000) as u32)
    }

    fn hop(&mut self, pcw: u32) -> HwResult {
        let f = &mut self.io.fh;
        if f.read32(FHCTL_HP_EN)? & ID == 0 {
            let seed = self.io.ap.read32(C1)? & PCW;
            f.write32(DVFS, 0)?;
            f.write32(DDS, seed | TRIGGER)?;
            f.update32(CFG, 5, 5)?;
            f.update32(FHCTL_HP_EN, ID, ID)?;
        }
        f.write32(DVFS, pcw | TRIGGER)?;
        f.poll_until(MON, PCW, pcw, 2, 5001, &mut self.delay)?;
        Ok(())
    }

    fn parked(&mut self, opp: Opp) -> HwResult {
        let old = self.live_con1()?;
        self.mux(PARK)?;
        self.io.fh.update32(FHCTL_HP_EN, ID, 0)?;
        self.io.fh.write32(CFG, 0)?;
        let new = (old & !(PCW | POS)) | (opp.pos << 24) | opp.pcw();
        self.io.ap.write32(C1, new | TRIGGER)?;
        self.delay.delay_us(20);
        if !self.pll_matches(opp)? {
            // Leave the clock parked. A stale PCW must not be reconnected
            // before the caller has restored the full handoff voltage.
            return Err(HwError::Io);
        }
        self.mux(PLL)
    }

    fn vgpu(&mut self, uv: u32) -> HwResult {
        // A transport error can occur after the selector write. Never
        // publish the previous voltage as a successful readback.
        self.uv = 0;
        self.gpu.set_uv(uv)?;
        if self.gpu.uv()? != uv {
            // The previous transfer may have reached the PMIC despite an
            // error. The consumer can then cache the correct request while
            // ELR (off) or DA (live) still holds a different selector.
            self.gpu.sync_uv()?;
            if self.gpu.uv()? != uv {
                return Err(HwError::Io);
            }
        }
        self.uv = uv;
        Ok(())
    }

    fn verified_vgpu(&mut self, uv: u32) -> HwResult {
        self.uv = 0;
        self.gpu.set_uv(uv)?;
        self.gpu.verify_pair(uv, SRAM_UV)?;
        self.uv = uv;
        Ok(())
    }

    fn vote(&mut self, uv: u32, trim: Trim) -> HwResult {
        if trim == Trim::NOMINAL {
            self.vgpu(uv)
        } else {
            self.verified_vgpu(uv)
        }
    }

    fn restore(&mut self) -> HwResult {
        let Curve::Restoring(err, uv) = self.curve else {
            return Ok(());
        };
        if !self.gpu_on || self.power == Power::RailsPending {
            return Ok(());
        }
        let uv = if matches!(
            self.power,
            Power::Partial | Power::Unconfirmed | Power::StopPending
        ) {
            SRAM_UV
        } else {
            uv
        };
        self.uv = 0;
        // Never sync after a rejected set: the cached vote could still be
        // the lower one. A successful set establishes the exact safe vote.
        self.gpu.set_uv(uv)?;
        if self.gpu.verify_pair(uv, SRAM_UV).is_err() {
            self.gpu.sync_uv()?;
            self.gpu.verify_pair(uv, SRAM_UV)?;
        }
        self.uv = uv;
        self.curve = Curve::Disabled(err);
        Ok(())
    }

    fn fail_trim(&mut self, err: HwError, safe_uv: u32) {
        self.curve = Curve::Restoring(err, safe_uv);
        // The caller reports the initiating failure. The pending state
        // blocks further clock changes if restoration also fails.
        let _ = self.restore();
    }

    /// Apply or revoke a qualified curve without relying on a CCF rate
    /// change. Never touch an off domain, and never trim an unknown clock.
    pub fn tune(&mut self, trim: Trim) -> HwResult {
        if self.power == Power::StopPending {
            return self.complete_stop();
        }
        if matches!(self.power, Power::Off | Power::RailsPending) {
            return Ok(());
        }
        self.restore()?;
        if let Some(err) = self.fault() {
            return if trim == Trim::NOMINAL {
                Ok(())
            } else {
                Err(err)
            };
        }
        let old = self.trim();
        if trim == Trim::NOMINAL && old == Trim::NOMINAL {
            return Ok(());
        }
        if !self.in_use() && trim != Trim::NOMINAL {
            return Err(HwError::Busy);
        }
        let expected = self.target.voltage(old);
        self.check_trial_clock()?;
        if let Err(err) = self.gpu.verify_pair(expected, SRAM_UV) {
            if old == Trim::NOMINAL {
                // No optional write was attempted. A missing DA source must
                // not break normal runtime resume on the original curve.
                self.curve = Curve::Disabled(err);
            } else {
                self.fail_trim(err, self.target.uv);
            }
            return Err(err);
        }
        let uv = self.target.voltage(trim);
        if uv != expected {
            if let Err(err) = self.verified_vgpu(uv) {
                self.fail_trim(err, self.target.uv);
                return Err(err);
            }
        }
        self.curve = Curve::Active(trim);
        Ok(())
    }

    /// Raise voltage first on the way up, lower it only after rate verification.
    pub fn set_rate(&mut self, hz: usize) -> HwResult {
        let opp = find(hz);
        if self.power == Power::StopPending {
            // Cache an off-state vote without racing voltage recovery.
            self.target = opp;
            return Ok(());
        }
        if matches!(
            self.power,
            Power::Off | Power::Partial | Power::RailsPending
        ) {
            self.restore()?;
            self.target = opp;
            return Ok(());
        }
        self.restore()?;
        let trim = self.trim();
        let result = self.change_rate(opp, trim);
        if let Err(err) = result {
            if self.power == Power::Unconfirmed {
                // MON can change again after a successful poll. Neither
                // endpoint bounds an unconfirmed clock, even at stock volts.
                self.fail_trim(err, SRAM_UV);
            } else if trim != Trim::NOMINAL {
                self.fail_trim(err, self.target.uv);
            }
        }
        result
    }

    fn change_rate(&mut self, opp: Opp, trim: Trim) -> HwResult {
        let nominal = trim == Trim::NOMINAL;
        let repark = self.power == Power::Unconfirmed;
        if repark {
            self.gpu.verify_pair(SRAM_UV, SRAM_UV)?;
            self.uv = SRAM_UV;
        } else if nominal {
            self.uv = self.gpu.uv()?;
            if self.uv == 0 {
                return Err(HwError::Io);
            }
        } else {
            let expected = self.target.voltage(trim);
            self.gpu.verify_pair(expected, SRAM_UV)?;
            self.uv = expected;
        }
        let uv = opp.voltage(trim);
        if uv > self.uv {
            self.vote(uv, trim)?;
        }
        self.power = Power::Unconfirmed;
        let park = repark
            || self.io.ap.read32(C1)? & POS != opp.pos << 24
            || self.io.top.read32(MUX_CFG)? & (SEL | PDN) != PLL;
        if park {
            self.parked(opp)?;
        } else {
            self.hop(opp.pcw())?;
        }
        // Gate, mux or DDS may have changed during the operation. Confirm
        // the complete path before publishing or lowering either curve.
        self.verify_clock(opp)?;
        self.power = Power::Running;
        self.target = opp;
        if uv < self.uv {
            self.vote(uv, trim)?;
        }
        Ok(())
    }

    fn protect(&mut self, acquire: bool) -> HwResult {
        let order = if acquire {
            [0, 1, 2, 3, 4]
        } else {
            [2, 3, 4, 0, 1]
        };
        for idx in order {
            let &(set, clr, sta, mask) = FENCES.get(idx).ok_or(HwError::Invalid)?;
            self.io
                .infra
                .write32(if acquire { set } else { clr }, mask)?;
            if acquire {
                self.io
                    .infra
                    .poll_until(sta, mask, mask, 5, 1001, &mut self.delay)?;
            }
        }
        Ok(())
    }

    fn domain(&mut self, id: usize, on: bool) -> HwResult {
        if id >= DOMAINS {
            return Err(HwError::Invalid);
        }
        let reg = PWR + 4 * id;
        let mask = 1 << (2 + id);
        let want = if on { mask } else { 0 };
        self.io.spm.write32(0, 0x0b16_0001)?;
        if !on && id == 1 {
            self.protect(true)?;
        }
        let s = &mut self.io.spm;
        if on {
            s.update32(reg, ON, ON)?;
            s.update32(reg, ON2, ON2)?;
        } else {
            s.update32(reg, SRAM_PDN, SRAM_PDN)?;
            s.poll_until(reg, SRAM_ACK, SRAM_ACK, 5, 1001, &mut self.delay)?;
            for (bit, value) in [(ISO, ISO), (CLK_DIS, CLK_DIS), (RST, 0), (ON, 0), (ON2, 0)] {
                s.update32(reg, bit, value)?;
            }
        }
        for left in (0..=1000).rev() {
            if s.read32(STATUS)? & mask == want && s.read32(STATUS2)? & mask == want {
                break;
            }
            if left == 0 {
                return Err(HwError::Timeout);
            }
            self.delay.delay_us(5);
        }
        if on {
            for (bit, value) in [(CLK_DIS, 0), (ISO, 0), (RST, RST), (SRAM_PDN, 0)] {
                s.update32(reg, bit, value)?;
            }
            s.poll_until(reg, SRAM_ACK, 0, 5, 1001, &mut self.delay)?;
            if id == 1 {
                self.protect(false)?;
            }
        }
        Ok(())
    }

    fn gate(&mut self, gate: bool) -> HwResult {
        self.io.base.write32(if gate { 4 } else { 8 }, 1)?;
        self.io
            .base
            .poll_until(0, 1, u32::from(gate), 5, 1001, &mut self.delay)?;
        Ok(())
    }

    fn domains_on(&mut self, first: usize) -> HwResult {
        for id in first..DOMAINS {
            self.domain(id, true)?;
        }
        self.gate(false)?;
        let b = &mut self.io.base;
        b.update32(0x20, 15 << 22, 15 << 22)?;
        b.update32(0x2c, 15 << 12, 15 << 12)?;
        b.update32(0xb0, 3 << 9, 0)?;
        b.update32(0xb4, 1 << 4, 1 << 4)?;
        b.update32(0xb0, (1 << 19) | (1 << 8), 0)?;
        b.update32(0x24, 1, 1)
    }

    fn disable_rails(&mut self) -> HwResult {
        if (self.io.spm.read32(STATUS)? | self.io.spm.read32(STATUS2)?) & 0x1fc != 0 {
            return Err(HwError::Busy);
        }
        self.power = Power::RailsPending;
        if self.gpu_on {
            self.uv = 0;
            // 7_vbuck1 is a single, uncoupled regulator with no parent.
            // On a provider error Linux still owns one reference, even
            // if W1C already reached the PMIC. Only success drops it.
            self.gpu.disable()?;
            self.gpu_on = false;
        }
        if self.sram_on {
            self.sram.disable()?;
            self.sram_on = false;
        }
        self.power = Power::Off;
        Ok(())
    }

    fn prepare(&mut self) -> HwResult {
        if !self.sram_on {
            self.sram.set_uv(SRAM_UV)?;
            self.sram.enable()?;
            self.sram_on = true;
        }
        if !self.sram.enabled()? || self.sram.uv()? != SRAM_UV {
            return Err(HwError::Io);
        }
        // A failed suspend or partial start can leave the old PLL and
        // domains live. Do not lower their supply to a new off-state vote.
        let recovering = matches!(self.curve, Curve::Restoring(_, _));
        self.vgpu(if self.first_boot || self.gpu_on || recovering {
            SRAM_UV
        } else {
            self.target.uv
        })?;
        if !self.gpu_on {
            self.gpu.enable()?;
            self.gpu_on = true;
        }
        // ELR is readable even on a disabled buck. Require the physical
        // enable (request and DA_EN) before any mux, PLL or SPM write.
        if !self.gpu.enabled()? {
            return Err(HwError::Again);
        }
        if self.gpu.uv()? != self.uv {
            return Err(HwError::Io);
        }
        if recovering {
            self.gpu.verify_pair(self.uv, SRAM_UV)?;
        }
        Ok(())
    }

    fn start(&mut self) -> HwResult {
        self.power = Power::Partial;
        if let Err(err) = self.prepare() {
            if self.gpu_on || self.gpu.enabled() == Ok(false) {
                let _ = self.disable_rails();
            }
            return Err(err);
        }
        if let Err(err) = self
            .mux(PARK)
            .and_then(|()| self.pll_power(true))
            .and_then(|()| self.init_hopper())
        {
            self.fail_trim(err, SRAM_UV);
            return Err(err);
        }
        // Partial domain handshakes retain the PLL and both supplies.
        self.domains_on(0)?;
        if let Err(err) = self
            .parked(self.target)
            .and_then(|()| self.verify_clock(self.target))
        {
            self.fail_trim(err, SRAM_UV);
            if !self.restoring() {
                self.stop()?;
            }
            return Err(err);
        }
        let finish = (|| {
            if self.uv != self.target.uv {
                self.vgpu(self.target.uv)?;
            }
            if let Curve::Restoring(err, _) = self.curve {
                self.gpu.verify_pair(self.target.uv, SRAM_UV)?;
                self.curve = Curve::Disabled(err);
            }
            self.io.base.write32(0x130, 3)
        })();
        if let Err(err) = finish {
            self.stop()?;
            return Err(err);
        }
        self.power = Power::Running;
        self.first_boot = false;
        Ok(())
    }

    // After a failed hop, prove MFGCFG is still accessible using only the
    // always-on status windows and PMICs. Never probe the island itself.
    fn can_finish_stop(&mut self) -> HwResult<bool> {
        if !self.gpu_on
            || !self.sram_on
            || self.uv != SRAM_UV
            || !self.gpu.enabled()?
            || !self.sram.enabled()?
        {
            return Ok(false);
        }
        self.gpu.verify_pair(SRAM_UV, SRAM_UV)?;
        let spm = &mut self.io.spm;
        if (spm.read32(STATUS)? & spm.read32(STATUS2)?) & 0x1fc != 0x1fc {
            return Ok(false);
        }
        for id in 0..DOMAINS {
            let state = spm.read32(PWR + 4 * id)?;
            if state & (RST | ISO | ON | ON2 | CLK_DIS | SRAM_PDN | SRAM_ACK) != RST | ON | ON2 {
                return Ok(false);
            }
        }
        for (_, _, sta, mask) in FENCES {
            if self.io.infra.read32(sta)? & mask != 0 {
                return Ok(false);
            }
        }
        let live = self.live_con1()? & (POS | PCW);
        let Some(opp) = OPPS.iter().find(|opp| live == (opp.pos << 24) | opp.pcw()) else {
            return Ok(false);
        };
        if self.io.fh.read32(FHCTL_HP_EN)? & ID != 0 && self.io.fh.read32(DVFS)? & PCW != opp.pcw()
        {
            return Ok(false);
        }
        self.verify_clock(*opp)?;
        Ok(true)
    }

    fn complete_stop(&mut self) -> HwResult {
        if self.users != 0 || self.power != Power::StopPending {
            return Err(HwError::Busy);
        }
        // Retry only the safety vote. Consume the stop opportunity *before*
        // checking the hardware. A failed check or stop leaves the supplies
        // held for the next full PM get without requeueing another stop.
        self.restore()?;
        self.power = Power::Partial;
        if !self.can_finish_stop()? {
            return Err(HwError::Busy);
        }
        self.stop()
    }

    fn stop(&mut self) -> HwResult {
        let q = self.io.base.read32(0xb4)?;
        let debug = self.io.base.read32(0x170)?;
        self.io.base.write32(0xb4, 1)?;
        self.io.base.write32(0x170, 3)?;
        let mut first = DOMAINS;
        let idle = self
            .io
            .base
            .poll_until(0x178, 4, 4, 5, 1001, &mut self.delay);
        let result = idle.and_then(|_| {
            self.gate(true)?;
            for id in (0..DOMAINS).rev() {
                first = id;
                self.domain(id, false)?;
            }
            Ok(())
        });
        if let Err(err) = result {
            if idle.is_ok() {
                if self.domains_on(first).is_err() {
                    self.power = Power::Partial;
                    return Err(HwError::Io);
                }
                self.io.base.write32(0x130, 3)?;
            }
            self.io.base.write32(0xb4, q)?;
            self.io.base.write32(0x170, debug)?;
            return Err(err);
        }
        self.power = Power::Partial;
        // PDN is active-high: gate hf_fmfg_ck before touching MFGPLL.
        HF_FMFG_CK.gate(&mut self.io.top)?;
        self.io.top.write32(MUX_UPDATE, UPDATE)?;
        self.pll_power(false)?;
        self.disable_rails()
    }

    /// Acquire one runtime reference.
    pub fn power_on(&mut self) -> HwResult {
        // Complete the previous put before taking a new get. An extra
        // enable on a retained consumer reference would not switch it on.
        match self.power {
            Power::RailsPending => {
                self.disable_rails()?;
                self.start()?;
            }
            Power::Off | Power::Partial | Power::StopPending => {
                self.restore()?;
                self.start()?;
            }
            Power::Unconfirmed => self.set_rate(self.target.khz as usize * 1000)?,
            Power::Running => self.restore()?,
        }
        self.users = self.users.checked_add(1).ok_or(HwError::Range)?;
        Ok(())
    }

    /// Stop only on the last reference.
    pub fn power_off(&mut self) -> HwResult {
        self.users = self.users.checked_sub(1).ok_or(HwError::Invalid)?;
        if self.users != 0 {
            return Ok(());
        }
        if self.power == Power::Unconfirmed {
            self.power = Power::StopPending;
            return self.complete_stop();
        }
        let result = self.stop();
        if let Err(err) = result {
            // A failed island handshake can retain both rails even if the
            // domain is no longer accessible. Restore before losing the vote.
            if self.power == Power::RailsPending {
                // The rail may already be physically off. Do not issue a
                // voltage write or a background wake to a disabled PMIC.
                self.curve = Curve::Restoring(self.fault().unwrap_or(err), SRAM_UV);
            } else if self.gpu_on && (self.trim() != Trim::NOMINAL || self.restoring()) {
                let uv = if self.power == Power::Running {
                    self.target.uv
                } else {
                    SRAM_UV
                };
                self.fail_trim(self.fault().unwrap_or(err), uv);
            }
        }
        if !self.gpu_on && self.fault().is_none() {
            // Revoke successful trials across PM but retain failed rollback
            // state until a new enable has rechecked both physical rails.
            self.curve = Curve::Active(Trim::NOMINAL);
        }
        result
    }

    /// Quiesce the bound provider before its mappings go away.
    pub fn shutdown(&mut self) -> HwResult {
        if self.power == Power::StopPending {
            return self.complete_stop();
        }
        if matches!(self.power, Power::Running | Power::Unconfirmed) {
            // If quiescing fails, no worker survives unbind to restore VGPU.
            let nominal = self.tune(Trim::NOMINAL);
            if self.power == Power::Unconfirmed {
                self.restore()?;
            }
            self.stop()?;
            nominal?;
        } else if self.gpu_on || (self.sram_on && !self.gpu.enabled()?) {
            self.restore()?;
            self.disable_rails()?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{Access::*, MockDelay, MockMmio};
    use std::{cell::RefCell, collections::VecDeque, rc::Rc, vec::Vec};

    type Log = Rc<RefCell<Vec<(&'static str, usize, u32)>>>;
    struct Bank(&'static str, MockMmio, Log);

    // Model W1S/W1C and the hardware acknowledgements. Keep a cross-bank
    // write trace in addition to the raw access log for each window.
    impl Mmio for Bank {
        fn read32(&mut self, off: usize) -> HwResult<u32> {
            self.1.read32(off)
        }
        fn write32(&mut self, off: usize, val: u32) -> HwResult {
            self.2.borrow_mut().push((self.0, off, val));
            self.1.write32(off, val)?;
            let regs = &mut self.1.regs;
            match (self.0, off) {
                ("top", 0x64) => *regs.entry(MUX_CFG).or_default() |= val,
                ("top", 0x68) => *regs.entry(MUX_CFG).or_default() &= !val,
                ("base", 4 | 8) => {
                    regs.insert(0, u32::from(off == 4));
                }
                ("spm", PWR..=0x320) => {
                    let mask = 1 << (2 + (off - PWR) / 4);
                    for (bit, sta) in [(ON, STATUS), (ON2, STATUS2)] {
                        let status = regs.entry(sta).or_default();
                        if val & bit != 0 {
                            *status |= mask;
                        } else {
                            *status &= !mask;
                        }
                    }
                    regs.insert(off, (val & !SRAM_ACK) | ((val & SRAM_PDN) << 4));
                }
                ("infra", _) => {
                    for (set, clr, sta, _) in FENCES {
                        if off == set {
                            *regs.entry(sta).or_default() |= val;
                        }
                        if off == clr {
                            *regs.entry(sta).or_default() &= !val;
                        }
                    }
                }
                _ => {}
            }
            Ok(())
        }
    }

    #[derive(Default)]
    struct Faults {
        accepted_uv: u32,
        refs: u32,
        enables: VecDeque<(bool, HwResult)>,
        disables: VecDeque<(bool, HwResult)>,
        feedback: VecDeque<HwResult>,
        // (does the write reach the PMIC, result seen by the caller)
        writes: VecDeque<(bool, HwResult)>,
    }
    struct Rail(&'static str, u32, bool, Log, Faults);
    impl Supply for Rail {
        fn set_uv(&mut self, uv: u32) -> HwResult {
            self.3.borrow_mut().push((self.0, 0, uv));
            let (applied, result) = self.4.writes.pop_front().unwrap_or((true, Ok(())));
            if applied {
                self.1 = uv;
            }
            if result.is_ok() {
                self.4.accepted_uv = uv;
            }
            result
        }
        fn sync_uv(&mut self) -> HwResult {
            let uv = self.4.accepted_uv;
            self.3.borrow_mut().push((self.0, 2, uv));
            let (applied, result) = self.4.writes.pop_front().unwrap_or((true, Ok(())));
            if applied {
                self.1 = uv;
            }
            result
        }
        fn uv(&mut self) -> HwResult<u32> {
            Ok(self.1)
        }
        fn enable(&mut self) -> HwResult {
            assert_eq!(self.4.refs, 0, "duplicate regulator reference");
            let (applied, result) = self.4.enables.pop_front().unwrap_or((true, Ok(())));
            if applied {
                self.2 = true;
            }
            if result.is_ok() {
                self.4.refs += 1;
            }
            result
        }
        fn disable(&mut self) -> HwResult {
            self.3.borrow_mut().push((self.0, 1, 0));
            assert_eq!(self.4.refs, 1, "unbalanced regulator put");
            let (applied, result) = self.4.disables.pop_front().unwrap_or((true, Ok(())));
            if applied {
                self.2 = false;
            }
            if result.is_ok() {
                self.4.refs -= 1;
            }
            result
        }
        fn enabled(&mut self) -> HwResult<bool> {
            Ok(self.2)
        }
        fn verify_pair(&mut self, gpu_uv: u32, sram_uv: u32) -> HwResult {
            assert_eq!(sram_uv, SRAM_UV);
            assert_eq!(self.0, "gpu");
            if !self.2 || self.1 != gpu_uv {
                return Err(HwError::Io);
            }
            self.4.feedback.pop_front().unwrap_or(Ok(()))
        }
    }

    fn provider() -> Mfg<Bank, Rail, MockDelay> {
        let log = Log::default();
        let bank = |name| Bank(name, MockMmio::default(), log.clone());
        let mut io = Banks {
            base: bank("base"),
            spm: bank("spm"),
            infra: bank("infra"),
            top: bank("top"),
            ap: bank("ap"),
            fh: bank("fh"),
        };
        io.base.1.regs.insert(0x178, 4);
        Mfg::new(
            io,
            Rail("gpu", 0, false, log.clone(), Faults::default()),
            Rail("sram", 0, false, log, Faults::default()),
            MockDelay::default(),
        )
    }

    #[test]
    fn same_divider_hop_enables_hp_and_verifies_live_mon_not_stale_con1() {
        let mut m = provider();
        m.power_on().unwrap();
        m.io.fh.1.regs.insert(0, 0x100);
        let stale = m.io.ap.1.regs[&C1];
        let dds = OPPS[1].pcw();
        m.io.fh.1.script(MON, [Ok(0), Ok(dds), Ok(dds)]);
        m.io.fh.2.borrow_mut().clear();
        m.set_rate(370000000).unwrap();
        assert_eq!(m.live(), (370000, 556250));
        assert_eq!(m.io.ap.1.regs[&C1], stale);
        assert_eq!(
            *m.io.fh.2.borrow(),
            [
                ("gpu", 0, 556250),
                ("fh", DVFS, 0),
                ("fh", DDS, stale & PCW | TRIGGER),
                ("fh", CFG, 5),
                ("fh", 0, 0x140),
                ("fh", DVFS, dds | TRIGGER)
            ]
        );
        assert_eq!(m.io.fh.1.log.last(), Some(&Read(MON, Ok(dds))));
        m.io.fh.1.regs.insert(MON, stale & PCW);
        m.io.fh.2.borrow_mut().clear();
        m.set_rate(350000000).unwrap();
        assert_eq!(
            *m.io.fh.2.borrow(),
            [("fh", DVFS, (stale & PCW) | TRIGGER), ("gpu", 0, 550000)]
        );
    }

    #[test]
    fn hop_timeout_does_not_publish_target_or_drop_voltage() {
        let mut m = provider();
        m.set_rate(836000000).unwrap();
        assert_eq!(m.live(), (0, 0));
        m.power_on().unwrap();
        let start = m.delay.elapsed_us;
        assert_eq!(m.set_rate(410000000), Err(HwError::Timeout));
        assert_eq!(m.delay.elapsed_us - start, 10000);
        assert_eq!(m.live(), (0, SRAM_UV));
        assert_eq!(m.ccf_khz(), 0);
        assert_eq!(m.target.khz, 836000);
        // If MON catches up after timeout, even a request for the old
        // frequency must re-enter the provider and park before resuming.
        m.io.fh.1.regs.insert(MON, OPPS[3].pcw());
        m.set_rate(836000000).unwrap();
        assert_eq!(m.ccf_khz(), 836000);
        assert_eq!(m.live(), (836000, 662500));
        m.power_off().unwrap();
        assert_eq!(m.ccf_khz(), 836000);
        assert_eq!(m.live(), (0, 0));
    }

    #[test]
    fn divider_change_parks_then_relinquishes_hopper_then_programs_pcw() {
        let mut m = provider();
        m.power_on().unwrap();
        m.io.fh.1.regs.extend([(0, ID), (MON, OPPS[0].pcw())]);
        m.io.top.2.borrow_mut().clear();
        let start = m.delay.elapsed_us;
        m.set_rate(390000000).unwrap();
        assert_eq!(m.live(), (390000, 556250));
        assert_eq!(m.delay.elapsed_us - start, 22);
        assert_eq!(
            *m.io.top.2.borrow(),
            [
                ("gpu", 0, 556250),
                ("top", 0x68, 0x8300),
                ("top", 0x64, 0x300),
                ("top", 4, UPDATE),
                ("fh", 0, 0),
                ("fh", CFG, 0),
                ("ap", C1, TRIGGER | (2 << 24) | OPPS[2].pcw()),
                ("top", 0x68, 0x8300),
                ("top", 0x64, 0x100),
                ("top", 4, UPDATE)
            ]
        );
    }

    #[test]
    fn active_high_gate_preserves_mux_parent() {
        let mut m = provider();
        let top = &mut m.io.top;
        top.1.regs.insert(MUX_CFG, PLL);
        HF_FMFG_CK.gate(top).unwrap();
        assert_eq!(top.read32(MUX_CFG), Ok(PLL | PDN));
        HF_FMFG_CK.ungate(top).unwrap();
        assert_eq!(top.read32(MUX_CFG), Ok(PLL));
        assert_eq!(*top.2.borrow(), [("top", 0x64, PDN), ("top", 0x68, PDN)]);
    }

    #[test]
    fn stop_gates_with_mux_set_before_pll_and_supply_shutdown() {
        let mut m = provider();
        m.power_on().unwrap();
        m.power_on().unwrap();
        m.io.top.2.borrow_mut().clear();
        m.power_off().unwrap();
        assert!(m.io.top.2.borrow().is_empty());
        m.power_off().unwrap();
        let writes = m.io.top.2.borrow();
        assert!(!writes.iter().any(|&(b, o, _)| b == "top" && o == 0x68));
        assert!(writes.ends_with(&[
            ("top", 0x64, 1 << 15),
            ("top", 4, 1 << 21),
            ("fh", 0, 0),
            ("ap", C0, 0),
            ("ap", C3, 3),
            ("ap", C3, 2),
            ("gpu", 1, 0),
            ("sram", 1, 0)
        ]));
        drop(writes);
        assert_eq!(m.live(), (0, 0));
        assert_eq!(m.power_off(), Err(HwError::Invalid));
    }

    #[test]
    fn seven_islands_with_mfg1_fences_and_exact_sram_edges() {
        let mut m = provider();
        m.power_on().unwrap();
        assert_eq!(m.io.spm.1.regs[&STATUS], 0x1fc);
        assert_eq!(m.io.spm.1.regs[&STATUS2], 0x1fc);
        m.power_off().unwrap();
        let writes = m.io.spm.2.borrow();
        let domains: Vec<_> = writes
            .iter()
            .filter(|&&(b, o, _)| b == "spm" && o != 0)
            .map(|&(_, o, v)| (o, v))
            .collect();
        let mut expected = Vec::new();
        for i in 0..7 {
            expected.extend([4, 12, 12, 12, 13, 13].map(|v| (0x308 + 4 * i, v)));
        }
        for i in (0..7).rev() {
            expected.extend(
                [0x10d, 0x110f, 0x111f, 0x111e, 0x111a, 0x1112].map(|v| (0x308 + 4 * i, v)),
            );
        }
        assert_eq!(domains, expected);
        let fences: Vec<_> = writes
            .iter()
            .filter(|&&(b, _, _)| b == "infra")
            .map(|&(_, o, v)| (o, v))
            .collect();
        assert_eq!(
            fences,
            [
                (0x2a4, 3 << 21),
                (0x718, 128),
                (0xbbc, 0xa0000),
                (0x2ac, 7 << 19),
                (0x718, 96),
                (0x2a8, 7 << 19),
                (0x714, 96),
                (0x2a0, 3 << 21),
                (0x714, 128),
                (0xbb8, 0xa0000)
            ]
        );
        assert_eq!(m.io.spm.1.regs[&STATUS2], 0);
    }

    #[test]
    fn bus_timeout_recovers_domains_and_keeps_power() {
        let mut m = provider();
        m.power_on().unwrap();
        m.io.infra
            .1
            .script(0x258, core::iter::repeat_n(Ok(0), 1001));
        assert_eq!(m.power_off(), Err(HwError::Timeout));
        assert_eq!(m.live(), (350000, 550000));
        assert!(m.gpu.2 && m.sram.2);
        assert_eq!(m.io.spm.1.regs[&STATUS], 0x1fc);
        assert_eq!(m.io.top.1.regs[&MUX_CFG], PLL);
        m.power_on().unwrap();
        m.power_off().unwrap();
    }

    #[test]
    fn all_stock_opps_round_trip_and_rate_clamps() {
        let mut m = provider();
        assert_eq!(round_rate(0), 350000000);
        assert_eq!(round_rate(usize::MAX), 836000000);
        assert_eq!(round_rate(370000500), 390000000);
        m.io.ap.1.regs.insert(C0, 1);
        for opp in OPPS {
            m.io.ap.1.regs.insert(C1, (opp.pos << 24) | opp.pcw());
            assert_eq!(m.read_khz(), Ok(opp.khz));
            assert_eq!(round_rate(opp.khz as usize * 1000), opp.khz as usize * 1000);
        }
    }

    #[test]
    fn trim_requires_two_fresh_sensors_and_expires_across_suspend() {
        assert_eq!(Trim::new(-1), Err(HwError::Range));
        assert_eq!(Trim::new(Trim::MAX_STEPS + 1), Err(HwError::Range));
        let trim = Trim::new(4).unwrap();
        let mut w = TrimWindow::new(trim, 300_000);
        assert_eq!(w.allowed(0), Trim::NOMINAL);
        for (t, temps, enabled) in [
            (1, Some([29_999, 50_000]), false),
            (2, Some([50_000, 70_001]), false),
            (3, Some([30_000, 70_000]), true),
            (4, Some([25_001, 74_999]), true),
            (5, Some([25_000, 50_000]), false),
            (6, Some([28_000, 60_000]), false),
            (7, Some([50_000, 50_000]), true),
            (8, Some([50_000, 75_000]), false),
            (9, Some([50_000, 72_000]), false),
            (10, Some([50_000, 50_000]), true),
            (11, None, false),
            (12, Some([i32::MIN, 50_000]), false),
            (13, Some([50_000, i32::MAX]), false),
            (14, Some([50_000; 2]), true),
        ] {
            w.sample(t, temps);
            assert_eq!(w.allowed(t) == trim, enabled);
        }
        assert_eq!(w.allowed(13), Trim::NOMINAL);
        assert_eq!(w.allowed(514), trim);
        assert_eq!(w.allowed(515), Trim::NOMINAL);
        w.sample(515, Some([27_000; 2]));
        assert_eq!(w.allowed(515), Trim::NOMINAL);
        w.sample(299_999, Some([45_000; 2]));
        assert_eq!(w.allowed(299_999), trim);
        assert_eq!(w.remaining_ms(299_999), 1);
        assert_eq!(w.allowed(300_000), Trim::NOMINAL);
        assert_eq!(w.requested(300_000), Trim::NOMINAL);
    }

    #[test]
    fn stale_sample_cannot_cross_a_request_or_power_cycle_in_the_same_millisecond() {
        let mut w = TrimWindow::new(Trim::new(1).unwrap(), 300_000);
        let previous = w.generation();
        w.replace(Trim::new(4).unwrap(), 300_250);
        let active = w.generation();
        assert!(w.observe(active, 250, None));
        assert!(!w.observe(previous, 250, Some([45_000, 46_000])));
        assert_eq!(w.allowed(250), Trim::NOMINAL);
        // A writer that read before the failed worker cannot commit
        // its older successful measurement at the very same timestamp.
        assert!(!w.observe(active, 250, Some([45_000, 46_000])));
        assert_eq!(w.allowed(250), Trim::NOMINAL);
        let fresh = w.generation();
        assert!(w.observe(fresh, 250, Some([45_000, 46_000])));
        assert!(!w.observe(fresh, 251, Some([45_000, 46_000])));
        assert_eq!(w.allowed(250).steps(), 4);
        w.invalidate();
        assert!(!w.observe(active, 250, Some([45_000, 46_000])));
        assert_eq!(w.allowed(250), Trim::NOMINAL);
    }

    #[test]
    fn every_trim_and_opp_pair_preserves_voltage_order_and_floor() {
        for steps in 0..=Trim::MAX_STEPS {
            let trim = Trim::new(steps).unwrap();
            for from in OPPS {
                for to in OPPS {
                    let mut m = provider();
                    m.set_rate(from.khz as usize * 1000).unwrap();
                    m.power_on().unwrap();
                    m.tune(trim).unwrap();
                    let before = from.voltage(trim);
                    let after = to.voltage(trim);
                    assert!(after >= 550_000 && after <= to.uv);
                    assert!(to.khz < from.khz || after >= before);
                    assert_eq!(m.live(), (from.khz, before));
                    m.io.fh.1.regs.insert(MON, to.pcw());
                    m.io.fh.2.borrow_mut().clear();
                    m.set_rate(to.khz as usize * 1000).unwrap();
                    assert_eq!(m.live(), (to.khz, after));
                    assert_eq!(m.sram.1, SRAM_UV);
                    m.verify_live().unwrap();
                    let writes = m.io.fh.2.borrow();
                    if after > before {
                        assert_eq!(writes.first(), Some(&("gpu", 0, after)));
                    } else if after < before {
                        assert_eq!(writes.last(), Some(&("gpu", 0, after)));
                    } else {
                        assert!(!writes.iter().any(|&(bank, _, _)| bank == "gpu"));
                    }
                }
            }
        }
    }

    #[test]
    fn fixed_rate_voltage_changes_are_synchronous_and_never_persist_across_power_off() {
        let mut m = provider();
        let step = Trim::new(1).unwrap();
        m.set_rate(836_000_000).unwrap();
        m.tune(step).unwrap();
        assert!(m.io.fh.2.borrow().is_empty());
        m.power_on().unwrap();
        assert_eq!(m.live(), (836_000, 662_500));
        m.io.fh.2.borrow_mut().clear();
        m.tune(step).unwrap();
        m.tune(step).unwrap();
        m.tune(Trim::NOMINAL).unwrap();
        assert_eq!(
            *m.io.fh.2.borrow(),
            [("gpu", 0, 656_250), ("gpu", 0, 662_500)]
        );
        m.tune(step).unwrap();
        m.power_off().unwrap();
        assert_eq!(m.trim(), Trim::NOMINAL);
        assert_eq!(m.verify_live(), Err(HwError::Busy));
        m.power_on().unwrap();
        assert_eq!(m.live(), (836_000, 662_500));
        assert_eq!(m.sram.1, SRAM_UV);
    }

    #[test]
    fn missing_feedback_before_first_trial_never_writes_or_breaks_nominal_resume() {
        let mut m = provider();
        m.set_rate(836_000_000).unwrap();
        m.power_on().unwrap();
        m.io.fh.2.borrow_mut().clear();
        m.gpu.4.feedback.push_back(Err(HwError::NoDev));
        let trim = Trim::new(2).unwrap();
        assert_eq!(m.tune(trim), Err(HwError::NoDev));
        assert_eq!(m.fault(), Some(HwError::NoDev));
        assert!(!m.restoring());
        assert!(m.io.fh.2.borrow().is_empty());
        m.power_off().unwrap();
        m.power_on().unwrap();
        assert_eq!(m.live(), (836_000, 662_500));
        assert_eq!(m.tune(trim), Err(HwError::NoDev));
        m.set_rate(350_000_000).unwrap();
    }

    #[test]
    fn stale_clock_or_disabled_rail_rejects_a_new_trial() {
        for fault in 0..4 {
            let mut m = provider();
            m.set_rate(836_000_000).unwrap();
            m.power_on().unwrap();
            let pcw = m.target.pcw();
            match fault {
                0 => m.gpu.2 = false,
                // Both values would round to 836 MHz. Only one is correct.
                1 => m.io.ap.1.regs.extend([(C1, (2 << 24) | (pcw + 1))]),
                2 => m.io.fh.1.regs.extend([(FHCTL_HP_EN, ID), (MON, pcw + 1)]),
                _ => m.io.top.1.regs.extend([(MUX_CFG, PLL | PDN)]),
            }
            m.io.fh.2.borrow_mut().clear();
            assert_eq!(m.tune(Trim::new(1).unwrap()), Err(HwError::Io));
            if fault == 0 {
                assert!(m.io.fh.2.borrow().is_empty());
            } else {
                assert_eq!(*m.io.fh.2.borrow(), [("gpu", 0, SRAM_UV)]);
                assert_eq!(m.ccf_khz(), 0);
            }
        }
    }

    #[test]
    fn post_write_failure_forces_cached_regulator_vote_to_be_reapplied() {
        let mut m = provider();
        m.set_rate(836_000_000).unwrap();
        m.power_on().unwrap();
        m.io.fh.2.borrow_mut().clear();
        // PMIF committed, then timed out. The regulator core believes the
        // old vote is still in force and coalesces the first rollback.
        m.gpu
            .4
            .writes
            .extend([(true, Err(HwError::Timeout)), (false, Ok(()))]);
        assert_eq!(m.tune(Trim::new(4).unwrap()), Err(HwError::Timeout));
        assert_eq!(m.live(), (836_000, 662_500));
        assert_eq!(m.fault(), Some(HwError::Timeout));
        assert!(!m.restoring());
        assert_eq!(
            *m.io.fh.2.borrow(),
            [
                ("gpu", 0, 637_500),
                ("gpu", 0, 662_500),
                ("gpu", 2, 662_500),
            ]
        );
    }

    #[test]
    fn failed_rollback_blocks_clock_changes_until_both_rails_confirm() {
        let mut m = provider();
        m.set_rate(836_000_000).unwrap();
        m.power_on().unwrap();
        m.gpu.4.feedback.extend([
            Ok(()),
            Err(HwError::Io),
            Err(HwError::Again),
            Err(HwError::Again),
            Err(HwError::Again),
            Err(HwError::Again),
        ]);
        assert_eq!(m.tune(Trim::new(1).unwrap()), Err(HwError::Io));
        assert!(m.restoring());
        assert_eq!(m.ccf_khz(), 0);
        assert_eq!(m.live(), (836_000, 0));
        m.io.fh.2.borrow_mut().clear();
        assert_eq!(m.set_rate(350_000_000), Err(HwError::Again));
        assert_eq!(
            *m.io.fh.2.borrow(),
            [("gpu", 0, 662_500), ("gpu", 2, 662_500)]
        );
        m.set_rate(350_000_000).unwrap();
        assert!(!m.restoring());
        assert_eq!(m.ccf_khz(), 350_000);
        assert_eq!(m.fault(), Some(HwError::Io));
        assert_eq!(m.live(), (350_000, 550_000));
    }

    #[test]
    fn real_feedback_failure_before_or_after_the_raise_cannot_start_a_hop() {
        for after_raise in [false, true] {
            let mut m = provider();
            m.set_rate(410_000_000).unwrap();
            m.power_on().unwrap();
            m.tune(Trim::new(1).unwrap()).unwrap();
            m.io.fh.2.borrow_mut().clear();
            if after_raise {
                m.gpu.4.feedback.push_back(Ok(()));
            }
            m.gpu.4.feedback.push_back(Err(HwError::Range));
            assert_eq!(m.set_rate(836_000_000), Err(HwError::Range));
            assert_eq!(m.fault(), Some(HwError::Range));
            assert_eq!(m.live(), (410_000, 562_500));
            assert_eq!(m.ccf_khz(), 410_000);
            assert!(m.io.fh.2.borrow().iter().all(|w| w.0 == "gpu"));
            m.io.fh.1.regs.insert(MON, OPPS[32].pcw());
            m.set_rate(836_000_000).unwrap();
            assert_eq!(m.ccf_khz(), 836_000);
            assert_eq!(m.live(), (836_000, 662_500));
        }
    }

    #[test]
    fn nominal_path_never_polls_optional_feedback_and_status_catches_a_late_fault() {
        let mut m = provider();
        m.gpu.4.feedback.push_back(Err(HwError::Io));
        m.power_on().unwrap();
        m.set_rate(836_000_000).unwrap();
        m.power_off().unwrap();
        m.power_on().unwrap();
        assert_eq!(m.gpu.4.feedback.pop_front(), Some(Err(HwError::Io)));
        m.tune(Trim::new(2).unwrap()).unwrap();
        m.gpu.4.feedback.push_back(Err(HwError::Io));
        assert_eq!(m.verify_live(), Err(HwError::Io));
        assert_eq!(m.live(), (836_000, 662_500));
        assert_eq!(m.fault(), Some(HwError::Io));
        assert_eq!(m.ccf_khz(), 836_000);
    }

    #[test]
    fn partial_start_never_applies_a_lower_off_vote_before_parking() {
        let mut m = provider();
        m.set_rate(836_000_000).unwrap();
        m.power_on().unwrap();
        m.power_off().unwrap();
        m.io.spm.1.script(STATUS, [Err(HwError::Io)]);
        assert_eq!(m.power_on(), Err(HwError::Io));
        assert!(m.gpu.2 && m.sram.2);
        m.set_rate(350_000_000).unwrap();
        m.io.fh.2.borrow_mut().clear();
        m.power_on().unwrap();
        assert_eq!(m.live(), (350_000, 550_000));
        let writes = m.io.fh.2.borrow();
        assert_eq!(writes.first(), Some(&("gpu", 0, SRAM_UV)));
        let pll = writes
            .iter()
            .position(|w| w == &("top", HF_FMFG_CK.set, PLL))
            .unwrap();
        let low = writes
            .iter()
            .position(|w| w == &("gpu", 0, 550_000))
            .unwrap();
        assert!(low > pll);
    }

    #[test]
    fn hop_timeout_covers_late_higher_rate_and_requires_park_before_lower_voltage() {
        let mut m = provider();
        m.set_rate(410_000_000).unwrap();
        m.power_on().unwrap();
        m.tune(Trim::new(1).unwrap()).unwrap();
        assert_eq!(m.set_rate(836_000_000), Err(HwError::Timeout));
        assert_eq!(m.fault(), Some(HwError::Timeout));
        assert_eq!(m.live(), (0, SRAM_UV));
        m.io.fh.1.regs.insert(MON, OPPS[32].pcw());
        m.io.fh.2.borrow_mut().clear();
        m.set_rate(410_000_000).unwrap();
        assert_eq!(m.live(), (410_000, 562_500));
        let writes = m.io.fh.2.borrow();
        assert!(writes.contains(&("top", HF_FMFG_CK.set, PARK)));
        assert_eq!(writes.last(), Some(&("gpu", 0, 562_500)));
    }

    #[test]
    fn failed_idle_shutdown_revokes_trim_before_the_next_reference() {
        let mut m = provider();
        m.set_rate(836_000_000).unwrap();
        m.power_on().unwrap();
        m.tune(Trim::new(2).unwrap()).unwrap();
        m.io.base.1.regs.insert(0x178, 0);
        assert_eq!(m.power_off(), Err(HwError::Timeout));
        assert_eq!(m.live(), (836_000, 662_500));
        assert!(!m.in_use());
        assert_eq!(m.fault(), Some(HwError::Timeout));
        m.power_on().unwrap();
        m.io.base.1.regs.insert(0x178, 4);
        m.power_off().unwrap();
        assert_eq!(m.live(), (0, 0));
    }

    #[test]
    fn partial_off_retries_without_accessing_the_gpu_island() {
        let mut m = provider();
        m.set_rate(836_000_000).unwrap();
        m.power_on().unwrap();
        m.tune(Trim::new(4).unwrap()).unwrap();
        m.io.spm
            .1
            .script(STATUS, [Err(HwError::Timeout), Err(HwError::Timeout)]);
        m.gpu
            .4
            .writes
            .extend([(false, Err(HwError::Busy)), (false, Err(HwError::Busy))]);
        assert_eq!(m.power_off(), Err(HwError::Io));
        assert!(m.gpu_on && m.sram_on && m.restoring());
        assert_ne!(m.io.spm.1.regs[&STATUS], 0);
        assert_eq!(m.gpu.1, 637_500);
        assert_eq!(m.ccf_khz(), 0);
        m.io.base.1.log.clear();
        m.io.fh.2.borrow_mut().clear();
        assert_eq!(m.tune(Trim::NOMINAL), Err(HwError::Busy));
        assert!(m.restoring());
        m.tune(Trim::NOMINAL).unwrap();
        assert_eq!(m.gpu.1, SRAM_UV);
        assert!(!m.restoring());
        assert_eq!(m.ccf_khz(), 0);
        assert!(m.io.base.1.log.is_empty());
        assert_eq!(*m.io.fh.2.borrow(), [("gpu", 0, SRAM_UV); 2]);
        m.power_on().unwrap();
        assert_eq!(m.live(), (836_000, 662_500));
        m.power_off().unwrap();
    }

    #[test]
    fn failed_rollback_survives_power_off_and_rechecks_da_after_cached_votes() {
        let mut m = provider();
        m.set_rate(836_000_000).unwrap();
        m.power_on().unwrap();
        m.gpu.4.writes.extend([
            (true, Err(HwError::Timeout)), // changed despite error
            (false, Ok(())),               // rollback coalesced
            (false, Err(HwError::Busy)),   // sync rejected
            (false, Ok(())),               // resume coalesced
            (false, Ok(())),               // sync succeeded without feedback
        ]);
        assert_eq!(m.tune(Trim::new(4).unwrap()), Err(HwError::Timeout));
        assert!(m.restoring());
        m.power_off().unwrap();
        assert!(!m.restoring() && !m.gpu_on && !m.sram_on);
        assert_eq!(m.power_on(), Err(HwError::Io));
        assert!(!m.gpu_on && !m.sram_on);
        m.gpu.4.writes.push_back((false, Ok(())));
        m.io.fh.2.borrow_mut().clear();
        m.power_on().unwrap();
        assert_eq!(m.live(), (836_000, 662_500));
        assert!(m.io.fh.2.borrow().contains(&("gpu", 2, SRAM_UV)));
        assert_eq!(m.fault(), Some(HwError::Timeout));
        assert!(!m.restoring());
    }

    #[test]
    fn unexpected_clock_before_or_during_trim_uses_full_handoff_voltage() {
        for active in [false, true] {
            let mut m = provider();
            let trim = Trim::new(1).unwrap();
            m.set_rate(410_000_000).unwrap();
            m.power_on().unwrap();
            if active {
                m.tune(trim).unwrap();
            }
            m.io.fh
                .1
                .regs
                .extend([(FHCTL_HP_EN, ID), (MON, OPPS[32].pcw())]);
            assert_eq!(m.tune(trim), Err(HwError::Io));
            assert_eq!(m.live(), (0, SRAM_UV));
            assert_eq!(m.ccf_khz(), 0);
            assert_eq!(m.fault(), Some(HwError::Io));
            m.set_rate(410_000_000).unwrap();
            assert_eq!(m.live(), (410_000, 562_500));
        }
    }

    #[test]
    fn repeated_post_commit_disable_errors_drain_the_original_reference_before_enable() {
        for steps in [0, 1, Trim::MAX_STEPS] {
            let mut m = provider();
            m.set_rate(836_000_000).unwrap();
            m.power_on().unwrap();
            m.tune(Trim::new(steps).unwrap()).unwrap();
            m.gpu.4.disables.extend([(true, Err(HwError::Timeout)); 3]);
            assert_eq!(m.power_off(), Err(HwError::Timeout));
            assert!(!m.gpu.2 && m.gpu_on && m.sram_on);
            assert_eq!((m.gpu.4.refs, m.sram.4.refs), (1, 1));
            assert_eq!(m.live(), (0, 0));
            assert_eq!(m.ccf_khz(), 0);
            assert!(!m.restoring());
            m.io.fh.2.borrow_mut().clear();
            for _ in 0..2 {
                assert_eq!(m.power_on(), Err(HwError::Timeout));
                assert_eq!((m.gpu.4.refs, m.sram.4.refs), (1, 1));
                assert_eq!(m.users, 0);
            }
            assert_eq!(*m.io.fh.2.borrow(), [("gpu", 1, 0); 2]);
            m.power_on().unwrap();
            assert!(m.gpu.2 && m.sram.2);
            assert_eq!((m.gpu.4.refs, m.sram.4.refs), (1, 1));
            assert_eq!(m.live(), (836_000, 662_500));
            m.verify_live().unwrap();
            m.power_off().unwrap();
            assert_eq!((m.gpu.4.refs, m.sram.4.refs), (0, 0));
        }
    }

    #[test]
    fn failed_enable_or_programmed_elr_without_da_never_reaches_spm() {
        let mut m = provider();
        m.gpu
            .4
            .enables
            .extend([(false, Ok(())), (true, Err(HwError::Timeout))]);
        assert_eq!(m.power_on(), Err(HwError::Again));
        assert_eq!((m.gpu.4.refs, m.sram.4.refs), (0, 0));
        assert_eq!(m.power_on(), Err(HwError::Timeout));
        assert!(m.gpu.2 && !m.gpu_on && m.sram_on);
        assert_eq!((m.gpu.4.refs, m.sram.4.refs), (0, 1));
        assert!(m
            .io
            .fh
            .2
            .borrow()
            .iter()
            .all(|w| matches!(w.0, "gpu" | "sram")));
        m.power_on().unwrap();
        assert_eq!((m.gpu.4.refs, m.sram.4.refs), (1, 1));
        m.power_off().unwrap();
        assert_eq!((m.gpu.4.refs, m.sram.4.refs), (0, 0));
    }

    #[test]
    fn changed_mon_after_successful_poll_demands_full_voltage_on_every_curve() {
        for steps in [0, 1, Trim::MAX_STEPS] {
            let mut m = provider();
            m.set_rate(410_000_000).unwrap();
            m.power_on().unwrap();
            m.tune(Trim::new(steps).unwrap()).unwrap();
            m.io.fh.1.script(MON, [Ok(OPPS[4].pcw())]);
            m.io.fh.1.regs.insert(MON, OPPS[32].pcw());
            assert_eq!(m.set_rate(431_000_000), Err(HwError::Io));
            assert_eq!(m.read_khz(), Ok(836_000));
            assert_eq!((m.gpu.1, m.ccf_khz()), (SRAM_UV, 0));
            assert_eq!(m.live(), (0, SRAM_UV));
            m.set_rate(410_000_000).unwrap();
            assert_eq!(m.live(), (410_000, 562_500));
        }
    }

    #[test]
    fn unconfirmed_clock_blocks_non_recovery_writes_across_repeated_faults() {
        for steps in [0, Trim::MAX_STEPS] {
            let mut m = provider();
            m.set_rate(410_000_000).unwrap();
            m.power_on().unwrap();
            m.tune(Trim::new(steps).unwrap()).unwrap();
            m.io.fh.1.script(MON, [Ok(OPPS[2].pcw())]);
            m.io.fh.1.regs.insert(MON, OPPS[32].pcw());
            m.gpu.4.writes.extend([(false, Err(HwError::Busy)); 4]);
            assert_eq!(m.set_rate(390_000_000), Err(HwError::Io));
            m.io.fh.2.borrow_mut().clear();
            assert_eq!(m.set_rate(350_000_000), Err(HwError::Busy));
            assert_eq!(m.power_off(), Err(HwError::Busy));
            assert_eq!(m.power_on(), Err(HwError::Busy));
            assert!(m.restoring());
            assert_eq!(m.users, 0);
            assert_eq!(*m.io.fh.2.borrow(), [("gpu", 0, SRAM_UV); 3]);
            m.power_on().unwrap();
            assert_eq!(m.users, 1);
            assert_eq!(m.live(), (410_000, 562_500));
            m.power_off().unwrap();
        }
    }

    fn lost_clock_last_put() -> Mfg<Bank, Rail, MockDelay> {
        let mut m = provider();
        m.set_rate(410_000_000).unwrap();
        m.power_on().unwrap();
        m.io.fh.1.script(MON, [Ok(OPPS[2].pcw())]);
        m.io.fh.1.regs.insert(MON, OPPS[32].pcw());
        m.gpu.4.writes.extend([(false, Err(HwError::Busy)); 2]);
        assert_eq!(m.set_rate(390_000_000), Err(HwError::Io));
        assert_eq!(m.power_off(), Err(HwError::Busy));
        assert!(m.restoring() && m.users == 0);
        m.io.fh.1.regs.insert(MON, OPPS[2].pcw());
        m.io.base.1.log.clear();
        m.io.fh.2.borrow_mut().clear();
        m
    }

    #[test]
    fn deferred_last_put_completes_once_after_clock_and_voltage_settle() {
        let mut m = lost_clock_last_put();
        m.gpu.4.writes.push_back((false, Err(HwError::Busy)));
        assert_eq!(m.tune(Trim::NOMINAL), Err(HwError::Busy));
        assert!(m.io.base.1.log.is_empty());
        m.tune(Trim::NOMINAL).unwrap();
        assert_eq!(m.users, 0);
        assert_eq!(m.live(), (0, 0));
        assert_eq!((m.gpu.4.refs, m.sram.4.refs), (0, 0));
        assert_eq!(m.io.spm.1.regs[&STATUS], 0);
        assert_eq!(m.io.spm.1.regs[&STATUS2], 0);
        m.io.fh.2.borrow_mut().clear();
        m.tune(Trim::NOMINAL).unwrap();
        assert!(m.io.fh.2.borrow().is_empty());
        assert_eq!(m.power_off(), Err(HwError::Invalid));
    }

    #[test]
    fn new_reference_supersedes_delayed_stop_under_the_controller_lock() {
        let mut m = lost_clock_last_put();
        m.power_on().unwrap();
        m.power_on().unwrap();
        m.io.fh.2.borrow_mut().clear();
        m.tune(Trim::NOMINAL).unwrap();
        assert_eq!(m.complete_stop(), Err(HwError::Busy));
        assert_eq!(m.users, 2);
        assert!(m.io.fh.2.borrow().is_empty());
        m.power_off().unwrap();
        assert_eq!(m.live(), (410_000, 562_500));
        m.power_off().unwrap();
    }

    #[test]
    fn deferred_stop_never_probes_an_uncertain_island_or_retries_a_failed_guard() {
        for fault in 0..10 {
            let mut m = lost_clock_last_put();
            match fault {
                0 => m.io.spm.1.regs.extend([(STATUS, 0)]),
                1 => m.io.spm.1.regs.extend([(STATUS2, 0)]),
                2 => m.io.spm.1.regs.extend([(PWR + 12, ON | ON2 | RST | ISO)]),
                3 => m.io.infra.1.regs.extend([(FENCES[0].2, FENCES[0].3)]),
                4 => m.io.top.1.regs.extend([(MUX_CFG, PARK)]),
                5 => m.io.ap.1.regs.extend([(C0, 0)]),
                6 => m.io.fh.1.regs.extend([(MON, OPPS[32].pcw())]),
                7 => m.io.spm.1.script(STATUS2, [Err(HwError::Io)]),
                8 => m.sram.2 = false,
                _ => {
                    m.io.fh
                        .1
                        .script(MON, [Ok(OPPS[2].pcw()), Ok(OPPS[32].pcw())])
                }
            }
            assert!(m.tune(Trim::NOMINAL).is_err());
            assert!(m.io.base.1.log.is_empty());
            assert_eq!(m.live(), (0, SRAM_UV));
            assert_eq!((m.gpu.4.refs, m.sram.4.refs), (1, 1));
            assert!(!m.restoring());
            m.tune(Trim::NOMINAL).unwrap();
            assert!(m.io.base.1.log.is_empty());
            assert_eq!(*m.io.fh.2.borrow(), [("gpu", 0, SRAM_UV)]);
        }
        let mut m = lost_clock_last_put();
        m.io.base.1.regs.insert(0x178, 0);
        assert_eq!(m.tune(Trim::NOMINAL), Err(HwError::Timeout));
        m.io.base.1.log.clear();
        m.tune(Trim::NOMINAL).unwrap();
        assert!(m.io.base.1.log.is_empty());
        assert_eq!(m.users, 0);
    }
}
