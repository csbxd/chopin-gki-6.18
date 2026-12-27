// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 TOP-RGU. REQ_MODE and REQ_IRQ belong to preloader thermal routing.
#![forbid(unsafe_code)]

use crate::hw_traits::{HwResult, Mmio};

const MODE: usize = 0x00;
const LENGTH: usize = 0x04;
const RELOAD: usize = 0x08;
const STATUS: usize = 0x0c;
const SWRST: usize = 0x14;
const NONRST: usize = 0x20;
const NONRST2: usize = 0x24;

/// Minimum resource size through the last word this controller uses.
pub const REGION_SIZE: usize = NONRST2 + 4;
/// Minimum whole-second timeout.
pub const MIN_TIMEOUT: u32 = 1;
/// Largest whole-second interval in the 11-bit, 64 Hz length field.
pub const MAX_TIMEOUT: u32 = 31;

const ENABLE: u32 = 1;
const EXTERNAL_POL_HIGH: u32 = 1 << 1;
const EXTERNAL_RESET: u32 = 1 << 2;
const IRQ_ENABLE: u32 = 1 << 3;
const AUTO_START: u32 = 1 << 4;
const IRQ_LEVEL: u32 = 1 << 5;
const DUAL_ENABLE: u32 = 1 << 6;
const MODE_KEY: u32 = 0x2200_0000;
const LENGTH_KEY: u32 = 0x8;
const RELOAD_KEY: u32 = 0x1971;
const SWRST_KEY: u32 = 0x1209;
const NONRST2_BYPASS_PWR_KEY: u32 = 1 << 13;
const RECOVERY: u32 = 1 << 1;
const LEGACY_BOOTLOADER: u32 = 1 << 2;
const STAGE_MASK: u32 = 7 << 29;
const STAGE_KERNEL: u32 = 3 << 29;
const RPMBP: u32 = 1 << 3;

/// Bound the watchdog interval before encoding it or reporting it to Linux.
pub fn timeout(sec: u32) -> u32 {
    sec.clamp(MIN_TIMEOUT, MAX_TIMEOUT)
}

/// MT6893 has eight cores. Never count the same acknowledgement twice.
#[derive(Default)]
pub struct Kicker {
    pending: u8,
}

impl Kicker {
    /// Begin a round only after every remaining online CPU checked in.
    pub fn begin(&mut self, online: u8) -> bool {
        self.pending &= online;
        if online == 0 || self.pending != 0 {
            return false;
        }
        self.pending = online;
        true
    }

    /// Only the final CPU is allowed to reload the counter.
    pub fn ack(&mut self, cpu: u8) -> bool {
        let bit = 1u8.checked_shl(cpu.into()).unwrap_or(0);
        if self.pending & bit == 0 {
            return false;
        }
        self.pending &= !bit;
        self.pending == 0
    }

    /// CPUs that have not yet checked in.
    pub fn pending(&self) -> u8 {
        self.pending
    }
}

/// Watchdog and software reset controller on an ordered register window.
pub struct Wdt<M> {
    io: M,
}

impl<M: Mmio> Wdt<M> {
    /// Borrow or own a TOP-RGU mapping without accessing the hardware.
    pub fn new(io: M) -> Self {
        Self { io }
    }

    /// MT6893 4.14 sets 32 seconds, saturated to the 11-bit hardware
    /// maximum. The first timeout raises the AP RGU IRQ, the second resets.
    /// The caller must register the IRQ before arming this mode.
    pub fn start_kicker(&mut self) -> HwResult {
        self.io.write32(LENGTH, (0x7ff << 5) | LENGTH_KEY)?;
        self.ping()?;
        self.arm_bypass_pwr_key()?;
        let mode = self.io.read32(MODE)? & !EXTERNAL_POL_HIGH;
        // On TOP-RGU v2 bit 4 is EXTRA_CNT, not the v1 auto-restart flag.
        self.io.write32(
            MODE,
            mode | MODE_KEY | ENABLE | EXTERNAL_RESET | IRQ_ENABLE | DUAL_ENABLE | AUTO_START,
        )
    }

    /// Select single-stage external reset, with no unhandled bark IRQ.
    pub fn start(&mut self, sec: u32) -> HwResult {
        self.set_timeout(sec)?;
        let mode =
            self.io.read32(MODE)? & !(DUAL_ENABLE | IRQ_ENABLE | IRQ_LEVEL | EXTERNAL_POL_HIGH);
        self.io
            .write32(MODE, mode | EXTERNAL_RESET | ENABLE | MODE_KEY)
    }

    /// Disable counting while preserving other MODE settings.
    pub fn stop(&mut self) -> HwResult {
        let mode = self.io.read32(MODE)?;
        self.io.write32(MODE, (mode & !ENABLE) | MODE_KEY)
    }

    /// Reload the running counter.
    pub fn ping(&mut self) -> HwResult {
        self.io.write32(RELOAD, RELOAD_KEY)
    }

    /// Load 64 ticks per second into LENGTH[15:5] and restart the count.
    pub fn set_timeout(&mut self, sec: u32) -> HwResult {
        self.io.write32(LENGTH, (timeout(sec) << 11) | LENGTH_KEY)?;
        self.ping()
    }

    /// Like MTK WDT v2 probe, distinguish a subsequent kernel reset
    /// from a crash in LK. Leave the previous-stage field untouched.
    pub fn mark_kernel_stage(&mut self) -> HwResult {
        self.io.update32(NONRST2, STAGE_MASK, STAGE_KERNEL)
    }

    /// Tell the preloader to boot again without waiting for the power key.
    pub fn arm_bypass_pwr_key(&mut self) -> HwResult {
        self.io
            .update32(NONRST2, NONRST2_BYPASS_PWR_KEY, NONRST2_BYPASS_PWR_KEY)
    }

    /// Preserve the reset cause and route a Linux restart command (without NUL).
    pub fn prepare_restart(&mut self, cmd: &[u8]) -> HwResult {
        let status = self.io.read32(STATUS)?;
        self.io.write32(NONRST, status)?;
        let mut mode = self.io.read32(MODE)? & !(DUAL_ENABLE | IRQ_ENABLE | ENABLE | AUTO_START);
        let flags = match cmd {
            b"rpmbp" => {
                mode |= AUTO_START;
                RPMBP | NONRST2_BYPASS_PWR_KEY
            }
            b"recovery" => RECOVERY | NONRST2_BYPASS_PWR_KEY,
            // MT6359 RTC carries FAST_BOOT. Like 4.14 arch_reset(), do not
            // set the normal reboot bypass bit on the bootloader path.
            b"bootloader" => {
                mode |= EXTERNAL_RESET;
                0
            }
            b"kpoc" | b"enter_kpoc" => 0,
            _ => {
                mode |= AUTO_START;
                NONRST2_BYPASS_PWR_KEY
            }
        };
        self.io.update32(
            NONRST2,
            RECOVERY | LEGACY_BOOTLOADER | RPMBP | NONRST2_BYPASS_PWR_KEY,
            flags,
        )?;
        self.io.write32(MODE, mode | MODE_KEY)
    }

    /// Issue one keyed reset request. Linux retries until reset takes effect.
    pub fn trigger_swrst(&mut self) -> HwResult {
        self.io.write32(SWRST, SWRST_KEY)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::hw_traits::HwError;
    use crate::mock::{Access::*, MockMmio};

    fn controller() -> Wdt<MockMmio> {
        Wdt::new(MockMmio::default())
    }

    #[test]
    fn stock_dual_mode_uses_all_11_length_bits() {
        let mut w = controller();
        w.io.regs.insert(MODE, 0x402);
        w.start_kicker().unwrap();
        assert_eq!(w.io.regs[&LENGTH], 0xffe8);
        assert_eq!(w.io.regs[&RELOAD], RELOAD_KEY);
        assert_eq!(w.io.regs[&MODE], 0x2200_045d);
        assert_eq!(w.io.regs[&NONRST2], NONRST2_BYPASS_PWR_KEY);
    }

    #[test]
    fn stock_kicker_needs_each_online_cpu_once() {
        for online in 1..=u8::MAX {
            let mut k = Kicker::default();
            assert!(k.begin(online));
            let mut reloads = 0;
            for cpu in 0..8 {
                reloads += u32::from(k.ack(cpu));
                assert!(!k.ack(cpu));
                if k.pending() != 0 {
                    assert!(!k.begin(online));
                }
            }
            assert_eq!(reloads, 1);
            assert!(k.begin(online));
        }
        let mut k = Kicker::default();
        assert!(k.begin(0xff));
        for cpu in 0..6 {
            assert!(!k.ack(cpu));
        }
        assert!(!k.begin(0xff));
        assert_eq!(k.pending(), 0xc0);
        assert!(k.begin(0x3f));
        assert!(!k.ack(7));
    }

    #[test]
    fn start_stop_and_ping_use_exact_keys_and_preserve_unrelated_bits() {
        let mut w = controller();
        w.io.regs.insert(0, 0x46a);
        w.start(31).unwrap();
        w.ping().unwrap();
        w.stop().unwrap();
        assert_eq!(
            w.io.log,
            [
                Write(4, 0xf808),
                Write(8, 0x1971),
                Read(0, Ok(0x46a)),
                Write(0, 0x2200_0405),
                Write(8, 0x1971),
                Read(0, Ok(0x2200_0405)),
                Write(0, 0x2200_0404),
            ]
        );
    }

    #[test]
    fn clamps_before_shifting_and_reloads_after_length() {
        for (sec, length) in [
            (0, 0x808),
            (1, 0x808),
            (15, 0x7808),
            (31, 0xf808),
            (32, 0xf808),
            (u32::MAX, 0xf808),
        ] {
            let mut w = controller();
            w.set_timeout(sec).unwrap();
            assert_eq!(w.io.log, [Write(4, length), Write(8, 0x1971)]);
            w.start(sec).unwrap();
            assert_eq!(w.io.regs[&4], length);
            assert_eq!(w.io.regs[&0], 0x2200_0005);
        }
    }

    #[test]
    fn bootloader_preserves_stage_and_clears_normal_reset_bypass() {
        let mut w = controller();
        w.io.regs.insert(NONRST2, 0x4c00_2004);
        w.mark_kernel_stage().unwrap();
        assert_eq!(w.io.regs[&NONRST2], 0x6c00_2004);
        w.prepare_restart(b"bootloader").unwrap();
        assert_eq!(w.io.regs[&NONRST2], 0x6c00_0000);
        assert_eq!(w.io.regs[&MODE], MODE_KEY | EXTERNAL_RESET);
    }

    #[test]
    fn restart_routes_every_command_and_preserves_reset_cause() {
        for (cmd, flag, auto) in [
            (&b""[..], 0, 0x10),
            (b"unknown", 0, 0x10),
            (b"recovery", 2, 0),
            (b"bootloader", 0, 0),
            (b"rpmbp", 8, 0x10),
            (b"kpoc", 0, 0),
            (b"enter_kpoc", 0, 0),
            (b"kpoc-extra", 0, 0x10),
        ] {
            let mut w = controller();
            let expected = if matches!(cmd, b"bootloader" | b"kpoc" | b"enter_kpoc") {
                0x80
            } else {
                0x2080 | flag
            };
            w.io.regs
                .extend([(0x0c, 0xabcd), (0x24, 0x208e), (0, 0x47f)]);
            w.prepare_restart(cmd).unwrap();
            assert_eq!(
                &w.io.log[..5],
                &[
                    Read(0xc, Ok(0xabcd)),
                    Write(0x20, 0xabcd),
                    Read(0, Ok(0x47f)),
                    Read(0x24, Ok(0x208e)),
                    Write(0x24, expected)
                ]
            );
            assert_eq!(w.io.regs[&0x24], expected);
            assert_eq!(w.io.log.last(), Some(&Write(0, 0x2200_0426 | auto)));
            assert!(!w.io.regs.contains_key(&0x14));
            w.trigger_swrst().unwrap();
            assert_eq!(w.io.log.last(), Some(&Write(0x14, 0x1209)));
        }
    }

    #[test]
    fn preloader_request_routing_is_never_accessed() {
        let mut w = controller();
        w.stop().unwrap();
        w.arm_bypass_pwr_key().unwrap();
        w.start(2).unwrap();
        w.ping().unwrap();
        w.prepare_restart(b"rpmbp").unwrap();
        w.trigger_swrst().unwrap();
        for access in w.io.log {
            let (Read(off, _) | Write(off, _)) = access;
            assert!(!matches!(off, 0x30 | 0x34)); // REQ_MODE, REQ_IRQ
            assert!(off < REGION_SIZE);
        }
    }

    #[test]
    fn failed_status_read_aborts_restart_before_first_write() {
        let mut w = controller();
        w.io.script(STATUS, [Err(HwError::Io)]);
        assert_eq!(w.prepare_restart(b""), Err(HwError::Io));
        assert_eq!(w.io.log, [Read(STATUS, Err(HwError::Io))]);
    }

    #[cfg(feature = "lab")]
    mod lab {
        use super::*;
        use crate::wdt_lab::{Feed, LabGuardState};

        const START: u64 = 1_234_567_890;
        const DEADLINE: u64 = START + 90_000_000_000;

        fn probe() -> (Wdt<MockMmio>, LabGuardState) {
            let mut w = controller();
            let state = LabGuardState::probe(&mut w, START).unwrap();
            (w, state)
        }

        #[test]
        fn probe_and_feeder_honor_absolute_deadline_once() {
            let (mut w, mut s) = probe();
            assert!(s.boot_guard_active());
            assert_eq!(s.suspend_guard_sec(), 0);
            assert_eq!(
                w.io.log,
                [
                    Read(0x24, Ok(0)),
                    Write(0x24, 0x2000),
                    Write(4, 0xf808),
                    Write(8, 0x1971),
                    Read(0, Ok(0)),
                    Write(0, 0x2200_0005),
                ]
            );
            assert_eq!(s.delay_ms(START), Some(10_000));
            for tick in 1..=8 {
                w.io.log.clear();
                assert_eq!(
                    s.feed(&mut w, START + tick * 10_000_000_000),
                    Ok(Feed::After(10_000))
                );
                assert_eq!(w.io.log, [Write(8, 0x1971)]);
            }
            s.set_boot_guard(&mut w, 1, DEADLINE - 1).unwrap();
            assert_eq!(s.delay_ms(DEADLINE - 1), Some(1));
            w.io.log.clear();
            assert_eq!(s.feed(&mut w, DEADLINE), Ok(Feed::Restart));
            assert_eq!(s.feed(&mut w, DEADLINE + 1), Ok(Feed::Idle));
            assert!(w.io.log.is_empty());
        }

        #[test]
        fn disarm_stops_idle_timer_and_stale_work() {
            let (mut w, mut s) = probe();
            assert_eq!(s.set_boot_guard(&mut w, 2, START), Err(HwError::Invalid));
            s.set_boot_guard(&mut w, 0, START).unwrap();
            assert!(!s.boot_guard_active());
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
            w.io.log.clear();
            assert_eq!(s.feed(&mut w, DEADLINE), Ok(Feed::Idle));
            assert_eq!(s.set_boot_guard(&mut w, 1, DEADLINE), Err(HwError::Busy));
            assert!(w.io.log.is_empty());
        }

        #[test]
        fn late_sysfs_write_cannot_outrun_a_delayed_feeder() {
            let (mut w, mut s) = probe();
            assert_eq!(s.set_boot_guard(&mut w, 0, DEADLINE), Err(HwError::Busy));
            assert_eq!(s.feed(&mut w, DEADLINE + 123), Ok(Feed::Restart));
        }

        #[test]
        fn cancelling_a_pending_handoff_stops_the_last_timer() {
            let (mut w, mut s) = probe();
            s.set_suspend_guard(&mut w, MAX_TIMEOUT).unwrap();
            s.set_boot_guard(&mut w, 0, START).unwrap();
            s.set_suspend_guard(&mut w, 0).unwrap();
            assert_eq!(s.delay_ms(START), None);
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
        }

        #[test]
        fn disabled_suspend_stops_and_resume_restores_boot_timer() {
            let (mut w, mut s) = probe();
            s.suspend_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
            assert_eq!(s.feed(&mut w, START), Ok(Feed::Idle));
            s.resume_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&MODE] & ENABLE, 1);
            assert_eq!(w.io.regs[&LENGTH], 0xf808);
            assert_eq!(s.delay_ms(DEADLINE + 1), Some(0));
            assert_eq!(s.feed(&mut w, DEADLINE + 1), Ok(Feed::Restart));
        }

        #[test]
        fn fifteen_second_guard_is_armed_only_at_noirq_and_consumed_once() {
            let (mut w, mut s) = probe();
            s.set_boot_guard(&mut w, 0, START).unwrap();
            assert_eq!(s.set_suspend_guard(&mut w, 32), Err(HwError::Range));
            s.set_suspend_guard(&mut w, 15).unwrap();
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
            w.io.regs.insert(NONRST2, 0x80);
            s.suspend_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&NONRST2], 0x2080);
            assert_eq!(w.io.regs[&LENGTH], 0x7808);
            assert_eq!(w.io.regs[&MODE] & ENABLE, 1);
            s.resume_noirq(&mut w).unwrap();
            assert_eq!(s.suspend_guard_sec(), 0);
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
            s.suspend_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
        }

        #[test]
        fn open_watchdog_survives_disarm_and_noirq_roundtrip() {
            let (mut w, mut s) = probe();
            s.user_timer(&mut w, Some(17)).unwrap();
            s.set_timeout(&mut w, 9).unwrap();
            assert_eq!(w.io.regs[&LENGTH], 0xf808);
            s.set_boot_guard(&mut w, 0, START).unwrap();
            assert_eq!(w.io.regs[&LENGTH], 0x4808);
            s.set_suspend_guard(&mut w, 15).unwrap();
            s.suspend_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&LENGTH], 0x7808);
            s.resume_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&LENGTH], 0x4808);
            assert_eq!(w.io.regs[&MODE] & ENABLE, 1);
            s.user_timer(&mut w, None).unwrap();
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
        }

        #[test]
        fn pending_suspend_handoff_survives_disarm_without_auto_reboot() {
            let (mut w, mut s) = probe();
            s.set_suspend_guard(&mut w, 1).unwrap();
            s.set_boot_guard(&mut w, 0, START).unwrap();
            assert_eq!(s.feed(&mut w, DEADLINE), Ok(Feed::After(10_000)));
            assert_eq!(w.io.regs[&LENGTH], 0xf808);
            s.suspend_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&LENGTH], 0x808);
            s.resume_noirq(&mut w).unwrap();
            assert_eq!(s.delay_ms(DEADLINE), None);
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
        }

        #[test]
        fn teardown_blocks_requeue_and_rearm() {
            let (mut w, mut s) = probe();
            s.shutdown(&mut w).unwrap();
            assert_eq!(s.feed(&mut w, START), Ok(Feed::Idle));
            assert_eq!(s.set_boot_guard(&mut w, 1, START), Err(HwError::Busy));
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
        }
    }
}
