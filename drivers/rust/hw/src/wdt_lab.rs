// SPDX-License-Identifier: GPL-2.0-only
//! Lab-only ownership of the single TOP-RGU counter. Times use boot time,
//! including time asleep, so delayed or frozen work never extends the deadline.
#![forbid(unsafe_code)]

use crate::hw_traits::{HwError, HwResult, Mmio};
use crate::wdt::{timeout, Wdt, MAX_TIMEOUT};

const DEADLINE_NS: u64 = 90_000_000_000;
const FEED_MS: u32 = 10_000;

/// Result of a freezable feeder invocation.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Feed {
    /// No further work.
    Idle,
    /// Schedule the next check in this many milliseconds.
    After(u32),
    /// Commit to a clean reboot outside the register lock.
    Restart,
}

/// Policy serialized with the corresponding register accesses by the driver.
pub struct LabGuardState {
    boot_guard_active: bool,
    suspend_guard_sec: u32,
    deadline_ns: u64,
    // Linux sets WDOG_ACTIVE after start returns. Track the request here
    // so a concurrent sysfs disarm cannot lose an in-flight open or close.
    user_timeout: Option<u32>,
    suspended: bool,
    // Keep feeding an already running counter until the pending noirq handoff.
    handoff: bool,
    shutdown: bool,
}

impl LabGuardState {
    /// Arm early recovery before publishing the watchdog or sysfs files.
    pub fn probe(w: &mut Wdt<impl Mmio>, now_ns: u64) -> HwResult<Self> {
        w.arm_bypass_pwr_key()?;
        w.start(MAX_TIMEOUT)?;
        Ok(Self {
            boot_guard_active: true,
            suspend_guard_sec: 0,
            deadline_ns: now_ns.saturating_add(DEADLINE_NS),
            user_timeout: None,
            suspended: false,
            handoff: false,
            shutdown: false,
        })
    }

    /// Current boot guard sysfs value.
    pub fn boot_guard_active(&self) -> bool {
        self.boot_guard_active
    }

    /// Pending or currently armed single-use suspend timeout.
    pub fn suspend_guard_sec(&self) -> u32 {
        self.suspend_guard_sec
    }

    fn restore(&self, w: &mut Wdt<impl Mmio>) -> HwResult {
        if self.shutdown {
            w.stop()
        } else if self.suspended {
            if self.suspend_guard_sec == 0 {
                w.stop()
            } else {
                w.arm_bypass_pwr_key()?;
                w.start(self.suspend_guard_sec)
            }
        } else if self.boot_guard_active || self.handoff {
            w.start(MAX_TIMEOUT)
        } else if let Some(sec) = self.user_timeout {
            w.start(sec)
        } else {
            w.stop()
        }
    }

    /// Record a Linux watchdog open, or a stop on close.
    pub fn user_timer(&mut self, w: &mut Wdt<impl Mmio>, sec: Option<u32>) -> HwResult {
        self.user_timeout = sec.map(timeout);
        self.handoff = false;
        self.restore(w)
    }

    /// Remember a new user timeout even while the lab timer owns LENGTH.
    pub fn set_timeout(&mut self, w: &mut Wdt<impl Mmio>, sec: u32) -> HwResult {
        if self.user_timeout.is_some() {
            self.user_timeout = Some(timeout(sec));
        }
        if !self.feeding() && !self.suspended && !self.shutdown {
            w.set_timeout(sec)?;
        }
        Ok(())
    }

    /// A write of one never extends the original deadline.
    pub fn set_boot_guard(&mut self, w: &mut Wdt<impl Mmio>, value: u32, now_ns: u64) -> HwResult {
        if value > 1 {
            return Err(HwError::Invalid);
        }
        if self.shutdown
            || self.suspended
            || ((self.boot_guard_active || value == 1) && now_ns >= self.deadline_ns)
        {
            return Err(HwError::Busy);
        }
        if self.boot_guard_active == (value == 1) {
            return Ok(());
        }
        self.boot_guard_active = value == 1;
        self.handoff = value == 0 && self.suspend_guard_sec != 0 && self.user_timeout.is_none();
        if self.boot_guard_active {
            w.arm_bypass_pwr_key()?;
        }
        self.restore(w)
    }

    /// Select the next noirq interval. Never load a short timeout early.
    pub fn set_suspend_guard(&mut self, w: &mut Wdt<impl Mmio>, sec: u32) -> HwResult {
        if sec > MAX_TIMEOUT {
            return Err(HwError::Range);
        }
        if self.shutdown || self.suspended {
            return Err(HwError::Busy);
        }
        self.suspend_guard_sec = sec;
        if self.handoff && sec == 0 {
            self.handoff = false;
            self.restore(w)?;
        }
        Ok(())
    }

    /// Arm only at the last suspend phase, stopping the counter by default.
    pub fn suspend_noirq(&mut self, w: &mut Wdt<impl Mmio>) -> HwResult {
        self.suspended = true;
        self.handoff = false;
        self.restore(w)
    }

    /// Consume the suspend guard even on an aborted suspend.
    pub fn resume_noirq(&mut self, w: &mut Wdt<impl Mmio>) -> HwResult {
        self.suspend_guard_sec = 0;
        self.suspended = false;
        self.restore(w)
    }

    fn feeding(&self) -> bool {
        self.boot_guard_active || self.handoff
    }

    /// Return the delay in milliseconds, or `None` when work can be cancelled.
    pub fn delay_ms(&self, now_ns: u64) -> Option<u32> {
        if self.suspended || self.shutdown || !self.feeding() {
            return None;
        }
        if !self.boot_guard_active {
            return Some(FEED_MS);
        }
        let remaining = self.deadline_ns.saturating_sub(now_ns).div_ceil(1_000_000);
        Some(remaining.min(u64::from(FEED_MS)) as u32)
    }

    /// Check the deadline before feeding. A stale callback after disarm is inert.
    pub fn feed(&mut self, w: &mut Wdt<impl Mmio>, now_ns: u64) -> HwResult<Feed> {
        match self.delay_ms(now_ns) {
            None => Ok(Feed::Idle),
            Some(0) => {
                self.shutdown = true;
                Ok(Feed::Restart)
            }
            Some(ms) => {
                w.ping()?;
                Ok(Feed::After(ms))
            }
        }
    }

    /// Block requeue and quiesce hardware on shutdown or failed probe.
    pub fn shutdown(&mut self, w: &mut Wdt<impl Mmio>) -> HwResult {
        self.shutdown = true;
        self.boot_guard_active = false;
        self.suspend_guard_sec = 0;
        self.handoff = false;
        w.stop()
    }
}
