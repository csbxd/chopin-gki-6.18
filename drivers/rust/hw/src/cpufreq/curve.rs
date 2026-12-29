// SPDX-License-Identifier: GPL-2.0-only
//! Voltage votes for a characterized 26G26G part. All values are absolute
//! MT6315 selectors. Never trim CCI, a boot vote or a 2.6 GHz endpoint.
#![forbid(unsafe_code)]

use super::{
    cci_opp, target_sram, Cluster, Delay, Dvfs, HwError, HwResult, Mmio, MuxLock, Regmap, CCI,
    CPU_CEILING, CPU_MIN, LITTLE,
};

/// One step restores the warm 4.14 EEM curve. Additional steps are bounded
/// experiments, tapered at the low end and withdrawn near maximum frequency.
pub const MAX_TRIM: u8 = 6;
const EEM: u8 = 1;

pub(super) fn vote(raw: u8, level: u8) -> u8 {
    if level == 0 || raw >= CPU_CEILING {
        return raw;
    }
    let eem = raw.saturating_sub(EEM).max(CPU_MIN);
    let extra = level
        .saturating_sub(EEM)
        .min(eem.saturating_sub(96))
        .min(132u8.saturating_sub(eem));
    eem.saturating_sub(extra)
}

/// Nominal EM reference, independent of transient cold/hot margins and
/// higher votes by other clusters sharing the same physical rail.
pub fn nominal_selector(c: Cluster, index: usize) -> u8 {
    c.table()
        .get(index)
        .map_or(0, |opp| vote(opp.selector, EEM))
}

/// Only a complete valid set of CPU temperatures may relax the margins.
/// Hysteresis avoids repeated rail writes close to the temperature edges.
pub fn thermal_trim(request: u8, current: u8, low: i32, high: i32) -> u8 {
    if request > MAX_TRIM || low > high || low <= 25_000 || high >= 80_000 {
        return 0;
    }
    if current == 0 && (low < 30_000 || high > 75_000) {
        return 0;
    }
    if high >= 75_000 || (current <= EEM && high > 70_000) || low < 30_000 {
        return request.min(EEM);
    }
    request
}

impl<M: Mmio, D: Delay, L: MuxLock, P: Mmio, R: Regmap> Dvfs<M, D, L, P, R> {
    /// Current confirmed profile, and whether a failed change still needs
    /// a voltage-only recovery before any further clock change.
    pub fn trim(&self) -> (u8, bool) {
        (self.trim, self.recover)
    }

    /// Last verified selectors for lab diagnostics. A pending transfer must
    /// not be reported as settled.
    pub fn rail_selectors(&self) -> Option<[u8; 4]> {
        if self.pp.pending.is_some() || self.sp.pending.is_some() || self.recover {
            return None;
        }
        Some([
            self.sp.live.cpu,
            self.sp.live.sram,
            self.pp.live.cpu,
            self.pp.live.sram,
        ])
    }

    pub(super) fn check_rates(&mut self, sp: bool, pp: bool, cci: Option<u32>) -> HwResult {
        let verified = self.clocks.check_users(self.current, sp, pp, cci);
        if let Err(e) = verified {
            // Neither of the cached shared votes can be trusted now.
            // Inhibit downvolts and clock writes until a fresh bind, and
            // cover all runtime clocks even if another rail was lower.
            self.settled_cci = None;
            self.faulty = true;
            self.recover = true;
            self.recover_trim()?;
            return Err(e);
        }
        Ok(())
    }

    fn verify_clocks(&mut self) -> HwResult {
        let cci = cci_opp(self.opp_idx, self.perf)?;
        if self.settled_cci != Some(cci.khz) || self.sp.live.cpu > CPU_CEILING {
            return Err(HwError::Again);
        }
        for c in [Cluster::Little, Cluster::Big, Cluster::Prime] {
            let i = c as usize;
            let opp = c
                .table()
                .get(
                    15usize
                        .checked_sub(self.opp_idx[i])
                        .ok_or(HwError::Invalid)?,
                )
                .ok_or(HwError::Invalid)?;
            if self.current[i] != opp.khz
                || (i != 0 && self.pp_votes.get(i - 1) != Some(&opp.selector))
            {
                return Err(HwError::Again);
            }
        }
        self.check_rates(true, true, Some(cci.khz))
    }

    fn resolve_pending(&mut self) -> HwResult {
        self.sp.resolve(&mut self.bus, &mut self.pmic)?;
        self.pp.resolve(&mut self.bus, &mut self.pmic)
    }

    /// A cap has been recorded but its downshift has not completed.
    pub fn above_cap(&self) -> bool {
        self.current
            .iter()
            .zip(&self.cap)
            .any(|(rate, cap)| rate > cap)
    }

    /// No new sample timer is needed when all changes have settled.
    pub fn pending(&self) -> bool {
        self.recover
            || self.pp.pending.is_some()
            || self.sp.pending.is_some()
            || (!self.faulty
                && (self.cleanup_error.is_some() || self.settled_cci.is_none() || self.above_cap()))
    }

    /// Drain a failed post-commit release even at the policy floor. Resolve
    /// pending writes on both pairs first. Do not touch a CPU PLL here.
    pub fn finish_pending(&mut self) -> HwResult {
        if !self.pending() {
            return Ok(());
        }
        self.resolve_pending()?;
        self.recover_trim()?;
        if self.faulty {
            return Ok(());
        }
        self.check_rates(true, true, None)?;
        self.set_cci_perf(self.perf)?;
        let pp = vote(self.pp_votes[0].max(self.pp_votes[1]), self.trim);
        if self.pp.needs_feedback(pp) {
            self.pp.confirm(&mut self.bus, &mut self.pmic, false)?;
            self.pp.move_to(&mut self.bus, &mut self.pmic, pp, false)?;
        }
        self.cleanup_error = None;
        Ok(())
    }

    // Clock rates and raw votes do not change here. If a release had failed,
    // recovery may raise voltage only, covering even an unresolved CCI vote.
    fn adjust(&mut self, level: u8, raise_only: bool) -> HwResult {
        let little = LITTLE
            .get(
                15usize
                    .checked_sub(self.opp_idx[0])
                    .ok_or(HwError::Invalid)?,
            )
            .ok_or(HwError::Invalid)?;
        let cci = cci_opp(self.opp_idx, self.perf)?;
        let cci_vote = if self.settled_cci == Some(cci.khz) {
            cci.selector
        } else {
            CCI[0].selector
        };
        let (sp, pp) = if self.faulty {
            (CCI[0].selector, CPU_CEILING)
        } else {
            (
                vote(little.selector, level).max(cci_vote),
                vote(self.pp_votes[0].max(self.pp_votes[1]), level),
            )
        };
        self.resolve_pending()?;
        self.sp.confirm(&mut self.bus, &mut self.pmic, false)?;
        self.pp.confirm(&mut self.bus, &mut self.pmic, false)?;
        if sp > self.sp.live.cpu || (!raise_only && self.sp.needs_feedback(sp)) {
            self.sp.move_to(&mut self.bus, &mut self.pmic, sp, false)?;
        }
        if pp > self.pp.live.cpu || (!raise_only && self.pp.needs_feedback(pp)) {
            self.pp.move_to(&mut self.bus, &mut self.pmic, pp, false)?;
        }
        if self.sp.live.cpu < sp
            || self.sp.live.sram < target_sram(sp)
            || self.pp.live.cpu < pp
            || self.pp.live.sram < target_sram(pp)
        {
            return Err(HwError::Range);
        }
        Ok(())
    }

    pub(super) fn recover_trim(&mut self) -> HwResult {
        if self.recover {
            self.adjust(0, true)?;
            self.trim = 0;
            self.recover = false;
        }
        Ok(())
    }

    /// Switch the profile as a single transaction under the caller's rail
    /// lock. On partial failure restore nominal voltage before more DVFS.
    pub fn set_trim(&mut self, level: u8) -> HwResult {
        if level > MAX_TRIM {
            return Err(HwError::Invalid);
        }
        self.recover_trim()?;
        if level == self.trim {
            return Ok(());
        }
        if level > self.trim {
            if self.faulty {
                return Err(HwError::Io);
            }
            self.verify_clocks()?;
        }
        self.recover = true;
        if let Err(e) = self.adjust(level, level < self.trim) {
            self.recover_trim()?;
            return Err(e);
        }
        self.trim = level;
        self.recover = false;
        Ok(())
    }
}

/// Measure activity across all four A78 cores so a single fast foreground
/// thread can still reach 2.6 GHz.
#[derive(Default)]
pub struct Sustained {
    consecutive: u8,
    tier: u8,
}

impl Sustained {
    /// The existing 200 ms idle sampler provides one observation. Allow
    /// a second at unrestricted speed, then avoid the steep PP/CCI elbow
    /// under sustained parallel load. Hold across brief scheduling gaps.
    pub fn update(&mut self, busy: u16, peak: Option<i32>) -> bool {
        let previous = self.tier;
        if let Some(mc) = peak.filter(|t| (0..=125_000).contains(t)) {
            if busy >= 300 {
                self.consecutive = self.consecutive.saturating_add(1);
            } else if busy < 225 || self.tier == 0 {
                self.consecutive = 0;
            }
            // The first unrestricted burst can heat the die by 10 C above
            // its next steady sample. Resist oscillation as it cools.
            self.tier = if self.consecutive < 5 {
                0
            } else if mc >= 80_000 || (previous >= 3 && mc >= 70_000) {
                3
            } else if mc >= 75_000 || (previous >= 2 && mc >= 65_000) {
                2
            } else {
                1
            };
        } else {
            *self = Self::default();
        }
        previous != self.tier
    }

    /// Per-policy targets in CPUFreq table order. The native thermal,
    /// PowerHAL and generic policy limits are resolved separately.
    pub fn limit(&self, c: Cluster) -> u32 {
        // Both A78 groups request PP selector 110 before trim at every
        // sustained tier. Reducing the A55 ceiling lowers the normal CCI
        // vote from 1021 to 949 MHz without changing either A78 rate.
        let index = match self.tier {
            1 => [15, 9, 8], // 2000 / 1740 / 1820 MHz
            2 => [14, 9, 8], // 1800 / 1740 / 1820 MHz
            3 => [12, 9, 8], // 1625 / 1740 / 1820 MHz
            _ => [15; 3],
        };
        c.table()
            .get(index[c as usize])
            .unwrap_or(&c.table()[15])
            .khz
    }
}
