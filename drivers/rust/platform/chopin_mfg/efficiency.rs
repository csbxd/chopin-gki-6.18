// SPDX-License-Identifier: GPL-2.0-only
//! Temperature and expiry interlocks. The hardware sequencer owns the curve.
use crate::{
    hw_traits::HwResult,
    kmi::{profile, sync::Storage, work::FreezableWork},
    mfg::{Trim, TrimWindow},
    mtcmos::Controller,
    tuning, with_controller,
};
use kernel::bindings as b;

// Keep one step of margin above the lowest tested warm voltage.
const RELEASE_STEPS: i32 = 5;
const _: () = assert!(RELEASE_STEPS < Trim::MAX_STEPS);
const ENABLED: bool = profile::LAB || RELEASE_STEPS != 0;
const POLL_MS: u64 = 250;
static WORK: Storage<FreezableWork> = Storage::zeroed();

pub(super) fn now_ms() -> u64 {
    // CLOCK_BOOTTIME ages leases and readings across system suspend.
    unsafe { b::ktime_get_with_offset(b::tk_offsets_TK_OFFS_BOOT) as u64 / 1_000_000 }
}

pub(super) fn temperatures() -> Option<[i32; 2]> {
    // Never nest a thermal zone lock inside LIVE or the clock framework.
    Some([
        tuning::temperature(c"lvts-gpu0")?,
        tuning::temperature(c"lvts-gpu1")?,
    ])
}

pub(super) struct Policy {
    pub(super) qualified: bool,
    pub(super) window: TrimWindow,
    // Ignore callbacks that started before a new request or power cycle.
    not_before: u64,
    next: u64,
    scheduled: Option<u64>,
}

impl Policy {
    pub(super) fn new() -> Self {
        let qualified = ENABLED && tuning::characterized();
        let trim = if qualified && !profile::LAB {
            Trim::new(RELEASE_STEPS).unwrap_or_default()
        } else {
            Trim::NOMINAL
        };
        Self {
            qualified,
            window: TrimWindow::new(trim, u64::MAX),
            not_before: 0,
            next: 0,
            scheduled: None,
        }
    }

    pub(super) fn generation(&self) -> u64 {
        self.window.generation()
    }

    pub(super) fn invalidate(&mut self) {
        if ENABLED {
            self.not_before = now_ms();
            self.window.invalidate();
        }
    }

    pub(super) fn resumed(&mut self) {
        if ENABLED {
            self.invalidate();
            // PM has already started nominal. Sample immediately so an
            // autosuspend shorter than POLL_MS can still benefit.
            self.next = self.not_before;
        }
    }

    profile::select_profile! {
        lab {
            pub(super) fn replace(
                &mut self,
                m: &mut Controller,
                at: u64,
                now: u64,
                temps: Option<[i32; 2]>,
            ) -> HwResult {
                let result = if at < self.not_before || now.saturating_sub(at) > POLL_MS {
                    self.next = now;
                    m.tune(Trim::NOMINAL)
                } else {
                    self.update(m, self.generation(), at, temps)
                };
                self.not_before = now;
                result
            }
        }
        release {}
    }

    pub(super) fn update(
        &mut self,
        m: &mut Controller,
        generation: u64,
        at: u64,
        temps: Option<[i32; 2]>,
    ) -> HwResult {
        if at < self.not_before || !self.window.observe(generation, at, temps) {
            return Ok(());
        }
        self.not_before = at;
        self.next = at.saturating_add(POLL_MS);
        let trim = if self.qualified && m.in_use() && tuning::boot_ready() && m.fault().is_none() {
            self.window.allowed(now_ms())
        } else {
            Trim::NOMINAL
        };
        m.tune(trim)
    }

    pub(super) fn enforce(&self, m: &mut Controller, now: u64) {
        if m.trim() != Trim::NOMINAL && self.window.allowed(now) != m.trim() {
            // set_rate retries unconfirmed restoration before any clock write.
            let _ = m.tune(Trim::NOMINAL);
        }
    }

    pub(super) fn before_rate(&self, m: &mut Controller) {
        if ENABLED && m.trim() != Trim::NOMINAL {
            self.enforce(m, now_ms());
        }
    }

    /// Called under LIVE after each operation. Keep absolute deadlines so
    /// frequent devfreq updates cannot postpone the worker indefinitely.
    pub(super) fn schedule(&mut self, m: &Controller) {
        // Even a stock clock can lose its DDS. Only an outstanding safety
        // recovery may queue work on an otherwise non-tuning build.
        if !ENABLED && !m.restoring() && self.scheduled.is_none() {
            return;
        }
        let now = now_ms();
        let left = self.window.remaining_ms(now);
        let at = if m.restoring() {
            self.next.min(now.saturating_add(POLL_MS)).max(now)
        } else if self.qualified && m.in_use() && m.fault().is_none() && left != 0 {
            self.next.min(now.saturating_add(left))
        } else if m.trim() != Trim::NOMINAL {
            now
        } else {
            if self.scheduled.take().is_some() {
                // SAFETY: see init(). A stale callback rechecks the request.
                unsafe { FreezableWork::cancel(WORK.ptr()) };
            }
            return;
        };
        if self.scheduled.is_some_and(|queued| queued <= at) {
            return;
        }
        self.scheduled = Some(at);
        let delay = at.saturating_sub(now).min(POLL_MS) as u32;
        // SAFETY: module init pins WORK, removal revokes LIVE before drain.
        unsafe { FreezableWork::schedule(WORK.ptr(), b::__msecs_to_jiffies(delay)) };
    }
}

unsafe extern "C" fn sample(_: *mut b::work_struct) {
    let Some(generation) = crate::generation() else {
        return;
    };
    let at = now_ms();
    let temps = (ENABLED && tuning::boot_ready())
        .then(temperatures)
        .flatten();
    with_controller(|m, policy| {
        policy.scheduled = None;
        // Preserve the failure for status. A pending recovery is requeued.
        policy.update(m, generation, at, temps)
    });
}

/// # Safety
/// Call once before publishing any controller.
pub(super) unsafe fn init() {
    unsafe { FreezableWork::init(WORK.ptr(), sample) };
}

pub(super) fn drain() {
    // SAFETY: the only controller has been unpublished under LIVE.
    unsafe { FreezableWork::drain(WORK.ptr()) };
}
