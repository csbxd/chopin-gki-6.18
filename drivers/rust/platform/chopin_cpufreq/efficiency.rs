// SPDX-License-Identifier: GPL-2.0-only
//! CPU energy policy. Reuse the pinned idle worker, without adding a poll
//! timer at idle or a new thermal/CPUFreq lock dependency.
use crate::{
    cpufreq::{thermal_trim, Cluster},
    hw_traits::HwResult,
    kmi::profile,
    tuning, Controller,
};
use kernel::{bindings as b, pr_warn};

// Reserve one 6.25 mV step above the deepest validated warm trial.
// The hardware layer tapers this request at the floor and boost end.
const RELEASE_STEPS: u8 = 5;
const _: () = assert!(RELEASE_STEPS < crate::cpufreq::MAX_TRIM);
const FRESH_MS: u64 = 500;

pub(super) fn now_ms() -> u64 {
    // SAFETY: CLOCK_BOOTTIME includes time spent suspended.
    unsafe { b::ktime_get_with_offset(b::tk_offsets_TK_OFFS_BOOT) as u64 / 1_000_000 }
}

pub(super) fn temperatures() -> Option<(i32, i32)> {
    let mut lo = i32::MAX;
    let mut hi = i32::MIN;
    for zone in crate::soc_thermal::LVTS {
        let mc = tuning::temperature(zone)?;
        lo = lo.min(mc);
        hi = hi.max(mc);
    }
    Some((lo, hi))
}

pub(super) struct Policy {
    pub(super) qualified: bool,
    requested: u8,
    until: u64,
    sampled: u64,
    fresh_until: u64,
    low: i32,
    high: i32,
    busy: u16,
    budget: bool,
    suspended: bool,
    pub(super) reset_samples: bool,
    fault: i32,
}

impl Policy {
    pub(super) fn new() -> Self {
        let qualified = tuning::characterized();
        Self {
            qualified,
            requested: if qualified && !profile::LAB {
                RELEASE_STEPS
            } else {
                0
            },
            until: if profile::LAB { 0 } else { u64::MAX },
            sampled: 0,
            fresh_until: 0,
            low: i32::MIN,
            high: i32::MIN,
            busy: 0,
            budget: qualified,
            suspended: false,
            reset_samples: false,
            fault: 0,
        }
    }

    fn requested(&self, now: u64) -> u8 {
        if self.qualified && !self.suspended && self.fault == 0 && now < self.until {
            self.requested
        } else {
            0
        }
    }

    // Do not carry yesterday's temperature across a stalled worker, expiry
    // or system suspend. No LVTS access under the DVFS lock.
    pub(super) fn before(&mut self, ctl: &mut Controller) -> HwResult {
        if ctl.trim() != (0, false) && (self.suspended || now_ms() >= self.fresh_until) {
            ctl.set_trim(0)?;
        }
        Ok(())
    }

    pub(super) fn track_little(&self, khz: u32) -> bool {
        khz >= 1_250_000
            && self.qualified
            && self.requested != 0
            && self.fault == 0
            && !self.suspended
            && (!profile::LAB || now_ms() < self.until)
    }

    pub(super) fn suspend(&mut self, ctl: &mut Controller) -> HwResult {
        self.fresh_until = 0;
        ctl.set_trim(0)?;
        ctl.finish_pending()?;
        ctl.sustained(0, None);
        self.busy = 0;
        self.suspended = true;
        Ok(())
    }

    pub(super) fn resume(&mut self) {
        self.suspended = false;
        self.reset_samples = true;
    }

    fn apply(&mut self, ctl: &mut Controller, at: u64, temps: Option<(i32, i32)>) -> HwResult {
        if at <= self.sampled {
            return Ok(());
        }
        self.sampled = at;
        self.fresh_until = at.saturating_add(FRESH_MS).min(self.until);
        (self.low, self.high) = temps.unwrap_or((i32::MIN, i32::MIN));
        let now = now_ms();
        let steps = if now < self.fresh_until && tuning::boot_ready() {
            thermal_trim(self.requested(now), ctl.trim().0, self.low, self.high)
        } else {
            0
        };
        let result = ctl.set_trim(steps);
        if let Err(e) = result {
            if !crate::cpufreq::transient(e) && self.fault == 0 {
                self.fault = e.to_errno();
                pr_warn!("CPU profile withdrawn rc={}\n", self.fault);
                ctl.set_trim(0)?;
            }
        }
        result
    }

    /// Return (refresh policies, reschedule). Called under LOCK after
    /// sampling the policies and LVTS outside it.
    pub(super) fn sample(
        &mut self,
        ctl: &mut Controller,
        busy: u16,
        active: bool,
        at: u64,
        temps: Option<(i32, i32)>,
    ) -> (bool, bool) {
        if self.suspended {
            return (false, false);
        }
        self.busy = busy;
        let peak = temps
            .filter(|(lo, _)| *lo >= 0 && self.budget && tuning::boot_ready())
            .map(|(_, high)| high);
        let refresh = ctl.sustained(busy, peak);
        let trial = profile::LAB && self.requested(now_ms()) != 0;
        // schedutil may keep the failed next_freq cached forever. After
        // recovery, trigger a fresh governor evaluation outside LOCK.
        let pending = ctl.pending();
        if ctl.finish_pending().is_ok() {
            let _ = self.apply(ctl, at, temps.filter(|_| active || trial));
        }
        (
            refresh || ctl.above_cap() || (pending && !ctl.pending()),
            trial || ctl.pending(),
        )
    }
}

pub(super) fn refresh() {
    for c in [Cluster::Little, Cluster::Big, Cluster::Prime] {
        crate::opp::refresh(c);
    }
}

profile::select_profile! {
    lab {
        use crate::{
            hw_traits::{integer, HwError},
            kmi::proc::{File, Seq, Tree}, status, with_live, LIVE,
        };
        use core::sync::atomic::Ordering;
        const LEASE: u64 = 300_000;

        fn access<T>(queue: bool, op: impl FnOnce(&mut Controller, &mut Policy) -> HwResult<T>) -> HwResult<T> {
            with_live(|ctl| {
                // SAFETY: with_live holds LOCK and pins LIVE. These fields
                // are disjoint from controller and the DDR controller.
                unsafe {
                    let s = LIVE.load(Ordering::Acquire);
                    if !(*s).running {
                        return Err(HwError::Again);
                    }
                    if queue { crate::idle::queue(s); }
                    op(ctl, &mut (*s).efficiency)
                }
            })
        }

        fn show(tag: u8, m: &mut Seq) -> i32 {
            status(access(false, |ctl, p| {
                p.before(ctl)?;
                let now = now_ms();
                if tag == 0 {
                    m.integer(i32::from(p.requested(now)));
                    return Ok(());
                }
                if tag == 1 {
                    m.integer(i32::from(p.budget));
                    return Ok(());
                }
                let (applied, restoring) = ctl.trim();
                let volts = ctl.rail_selectors().unwrap_or([0; 4]);
                m.field(c"qualified=", i32::from(p.qualified));
                m.field(c" boot_ready=", i32::from(tuning::boot_ready()));
                m.field(c" requested=", i32::from(p.requested(now)));
                m.field(c" remaining_ms=", p.until.saturating_sub(now).min(LEASE) as i32);
                m.field(c" applied=", i32::from(applied));
                m.field(c" lo_mc=", p.low);
                m.field(c" hi_mc=", p.high);
                m.field(c" busy=", i32::from(p.busy));
                m.field(c" limit=", ctl.sustained_limit(Cluster::Big) as i32);
                m.field(c" sp=", i32::from(volts[0]));
                m.field(c" sp_sram=", i32::from(volts[1]));
                m.field(c" pp=", i32::from(volts[2]));
                m.field(c" pp_sram=", i32::from(volts[3]));
                m.field(c" restoring=", i32::from(restoring));
                m.field(c" fault=", p.fault);
                m.newline();
                Ok(())
            }))
        }

        fn write(tag: u8, input: &[u8]) -> i32 {
            let Ok(v) = integer(input) else {return HwError::Invalid.to_errno()};
            let at = now_ms();
            let temps = (tag == 0 && v != 0).then(temperatures).flatten();
            let mut changed = false;
            let rc = status(access(true, |ctl,p| {
                if v != 0 && (!p.qualified || !tuning::boot_ready() || p.suspended) {
                    return Err(HwError::Again);
                }
                match tag {
                    0 if (0..=i32::from(crate::cpufreq::MAX_TRIM)).contains(&v) => {
                        if v != 0 && p.fault != 0 { return Err(HwError::Io); }
                        // Revoke first. A failed write must never become an
                        // active trial during the next worker iteration.
                        p.requested = 0;
                        p.until = 0;
                        p.sampled = now_ms();
                        p.fresh_until = 0;
                        ctl.set_trim(0)?;
                        ctl.finish_pending()?;
                        if v != 0 {
                            let now = now_ms();
                            if now.saturating_sub(at) >= 50 { return Err(HwError::Again); }
                            let (low, high) = temps.ok_or(HwError::Again)?;
                            let steps = thermal_trim(v as u8, 0, low, high);
                            ctl.set_trim(steps)?;
                            p.requested = v as u8;
                            p.until = at.saturating_add(LEASE);
                            p.sampled = now;
                            p.fresh_until = at.saturating_add(FRESH_MS);
                            p.low = low;
                            p.high = high;
                        }
                        Ok(())
                    }
                    1 if matches!(v,0|1) => {
                        p.budget = v == 1;
                        changed = ctl.sustained(0,None);
                        Ok(())
                    }
                    _ => Err(HwError::Invalid),
                }
            }));
            if changed {refresh();}
            rc
        }
        static TRIM: File = File {tag: 0, show, write};
        static BUDGET: File = File {tag: 1, show, write};
        static STATUS: File = File {tag: 2, show, write};
        pub(super) fn register(tree: &Tree) -> Result<(), i32> {
            let dir = tree.root();
            dir.create(c"trim", 0o600, &TRIM)?;
            dir.create(c"sustained", 0o600, &BUDGET)?;
            dir.create(c"efficiency_status", 0o400, &STATUS)
        }
    }
    release {
        pub(super) fn register(_: &crate::kmi::proc::Tree) -> Result<(), i32> {Ok(())}
    }
}
