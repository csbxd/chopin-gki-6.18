// SPDX-License-Identifier: GPL-2.0-only
//! MT6358 calendar, clock-domain commits and alarm state machine.
#![forbid(unsafe_code)]

use crate::hw_traits::{Delay, HwError, HwResult, Regmap};

/// Unix timestamp at the 1968 hardware epoch.
pub const RANGE_MIN: i64 = -63_158_400;
/// Last representable second in 2095.
pub const RANGE_MAX: u64 = 3_976_214_399;

#[derive(Default, Debug, Clone, Copy, PartialEq, Eq)]
/// Calendar in Linux RTC units.
pub struct Time {
    /// Second (0–59).
    pub tm_sec: i32,
    /// Minute (0–59).
    pub tm_min: i32,
    /// Hour (0–23).
    pub tm_hour: i32,
    /// One-based day of month.
    pub tm_mday: i32,
    /// Zero-based month.
    pub tm_mon: i32,
    /// Years since 1900.
    pub tm_year: i32,
    /// Sunday is zero; invalid dates return -1.
    pub tm_wday: i32,
    /// One-based day of year, or -1 for invalid dates.
    pub tm_yday: i32,
    /// Daylight saving indicator, always zero on read.
    pub tm_isdst: i32,
}
const BBPU: u32 = 0;
const CBUSY: u32 = 1 << 6;
const IRQ_STA: u32 = 0x02;
const IRQ_EN: u32 = 0x04;
const AL: u32 = 1;
const ONESHOT_AL: u32 = (1 << 2) | AL;
const AL_MASK: u32 = 0x08;
const MASK_DOW: u32 = 1 << 4;
const TC_SEC: u32 = 0x0a;
const AL_SEC: u32 = 0x18;
// MT6358 misc uses DSN + 0x34. The RTC MFD resource starts at DSN + 8.
const PDN1: u32 = 0x2c;
const FAST_BOOT: u32 = 1 << 13;
const PDN2: u32 = 0x2e;
const PWRON_ALARM: u32 = 1 << 4;
// Relative to BBPU (0x588). MT6358/9 WRTGR is 0x5c2, unlike MT6397 (+0x3c).
const WRTGR: u32 = 0x3a;
const YEAR_BASE: i32 = 1968 - 1900;
/// Seven consecutive PMIC words from seconds through year.
pub type Fields = [u16; 7];
// DOW is ignored for alarms. Its register and the upper bits hold other PMIC state.
const AL_FIELDS: Fields = [0x3f, 0x3f, 0x1f, 0x1f, 0, 0xf, 0x7f];

// 1968-01-01 was Monday. The only century in the 128-year window is a leap year.
// Derive the weekday from the date, since bootloaders do not maintain TC_DOW.
fn calendar(tm: &Time) -> HwResult<(i32, i32)> {
    if !(YEAR_BASE..=YEAR_BASE + 127).contains(&tm.tm_year) {
        return Err(HwError::Range);
    }
    let year = tm.tm_year - YEAR_BASE;
    let days = [
        31,
        if year % 4 == 0 { 29 } else { 28 },
        31,
        30,
        31,
        30,
        31,
        31,
        30,
        31,
        30,
        31,
    ];
    let month = tm.tm_mon as usize;
    if month >= 12
        || !(1..=days[month]).contains(&tm.tm_mday)
        || !(0..24).contains(&tm.tm_hour)
        || !(0..60).contains(&tm.tm_min)
        || !(0..60).contains(&tm.tm_sec)
    {
        return Err(HwError::Invalid);
    }
    let prior = days[..month]
        .iter()
        .copied()
        .fold(0i32, i32::saturating_add);
    let yday = prior.saturating_add(tm.tm_mday).saturating_sub(1);
    Ok((
        ((1 + year * 365 + (year + 3) / 4).saturating_add(yday)) % 7,
        yday,
    ))
}

/// Validate and encode the calendar, deriving the weekday.
pub fn encode(tm: &Time) -> HwResult<Fields> {
    let (wday, _) = calendar(tm)?;
    Ok([
        tm.tm_sec as u16,
        tm.tm_min as u16,
        tm.tm_hour as u16,
        tm.tm_mday as u16,
        wday.saturating_add(1) as u16,
        tm.tm_mon.saturating_add(1) as u16,
        tm.tm_year.saturating_sub(YEAR_BASE) as u16,
    ])
}

/// Decode masked fields, including unprogrammed alarm values.
pub fn decode(v: Fields) -> Time {
    let mut tm = Time {
        tm_sec: (v[0] & 63) as i32,
        tm_min: (v[1] & 63) as i32,
        tm_hour: (v[2] & 31) as i32,
        tm_mday: (v[3] & 31) as i32,
        tm_mon: (v[5] & 15) as i32 - 1,
        tm_year: (v[6] & 127) as i32 + YEAR_BASE,
        tm_wday: -1,
        tm_yday: -1,
        tm_isdst: 0,
    };
    // Unprogrammed alarm fields may be invalid. Let the RTC core recognize them.
    if let Ok((day, yday)) = calendar(&tm) {
        tm.tm_wday = day;
        tm.tm_yday = yday.saturating_add(1); // Linux rtc_time64_to_tm uses a one-based day of year.
    }
    tm
}

/// Bulk 16-bit reads are needed for coherent snapshots of the calendar.
pub trait ClockIo: Regmap + Delay {
    /// Read a calendar or alarm in one transaction.
    fn fields(&mut self, reg: u32) -> HwResult<Fields>;
    /// Write seven consecutive words.
    fn write_fields(&mut self, reg: u32, data: &Fields) -> HwResult;
    /// Monotonic nanoseconds for busy deadlines.
    fn now_ns(&self) -> i64;

    /// LK consumes PDN1.FAST_BOOT on the next reset. Do not touch the
    /// factory-reset field, normal restart, fastbootd or the alarm words.
    fn mark_bootloader(&mut self, command: &[u8]) -> HwResult {
        if command != b"bootloader" {
            return Ok(());
        }
        self.update_bits(PDN1, FAST_BOOT, FAST_BOOT)?;
        self.trigger()?;
        if self.read(PDN1)? & FAST_BOOT == 0 {
            return Err(HwError::Io);
        }
        Ok(())
    }

    /// Program and commit a valid date.
    fn set_time(&mut self, time: &Time) -> HwResult {
        self.write_fields(TC_SEC, &encode(time)?)?;
        self.trigger()
    }
    /// Return enabled, pending and comparator date without clearing IRQ_STA.
    fn read_alarm(&mut self) -> HwResult<(bool, bool, Time)> {
        Ok((
            self.read(IRQ_EN)? & AL != 0,
            self.read(PDN2)? & PWRON_ALARM != 0,
            decode(self.fields(AL_SEC)?),
        ))
    }
    // Reading IRQ_STA acknowledges it. Report that event even if the follow-up
    // commit fails; a second read would silently lose it.
    /// Consume one status sample and return the disarm result for an alarm.
    fn irq(&mut self) -> HwResult<Option<HwResult>> {
        if self.read(IRQ_STA)? & AL == 0 {
            return Ok(None);
        }
        Ok(Some(self.enable(false)))
    }
    /// Commit buffered PMIC writes and wait up to one second.
    fn trigger(&mut self) -> HwResult {
        self.write(WRTGR, 1)?;
        let start = self.now_ns();
        while self.read(BBPU)? & CBUSY != 0 {
            if self.now_ns().wrapping_sub(start) >= 1_000_000_000 {
                return Err(HwError::Timeout);
            }
            self.delay_us(10);
        }
        Ok(())
    }
    /// Retry a snapshot spanning a seconds rollover.
    fn time(&mut self) -> HwResult<Time> {
        for _ in 0..3 {
            let data = self.fields(TC_SEC)?;
            // Retry if the minute carried while reading the remaining six registers.
            if self.read(TC_SEC)? & 63 >= (data[0] & 63) as u32 {
                let tm = decode(data);
                if tm.tm_wday < 0 {
                    return Err(HwError::Invalid);
                }
                return Ok(tm);
            }
        }
        Err(HwError::Again)
    }
    /// Enable or disable both one-shot and alarm bits.
    fn enable(&mut self, on: bool) -> HwResult {
        self.update_bits(IRQ_EN, ONESHOT_AL, if on { ONESHOT_AL } else { 0 })?;
        self.trigger()
    }
    /// Drain stale status and commit the new alarm while preserving PMIC state.
    fn alarm(&mut self, time: &Time, enabled: bool) -> HwResult {
        let new = encode(time)?;
        let mut fields = self.fields(AL_SEC)?;
        for ((old, val), mask) in fields.iter_mut().zip(new).zip(AL_FIELDS) {
            *old = (*old & !mask) | (val & mask);
        }
        // Disarm and drain a stale event before committing the new comparator and enable together.
        self.update_bits(IRQ_EN, AL, 0)?;
        self.update_bits(PDN2, PWRON_ALARM, 0)?;
        self.trigger()?;
        self.read(IRQ_STA)?;
        self.write_fields(AL_SEC, &fields)?;
        self.write(AL_MASK, MASK_DOW)?;
        self.enable(enabled)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{Access, MockRegmap};

    impl Delay for MockRegmap {
        fn delay_us(&mut self, us: u32) {
            *self.0.regs.entry(0x100).or_default() += us;
        }
    }
    impl ClockIo for MockRegmap {
        fn now_ns(&self) -> i64 {
            i64::from(*self.0.regs.get(&0x100).unwrap_or(&0)) * 1000
        }
        fn fields(&mut self, reg: u32) -> HwResult<Fields> {
            let mut out = [0; 7];
            for (i, v) in out.iter_mut().enumerate() {
                *v = self.read(reg + 2 * i as u32)? as u16;
            }
            Ok(out)
        }
        fn write_fields(&mut self, reg: u32, data: &Fields) -> HwResult {
            for (i, v) in data.iter().enumerate() {
                self.write(reg + 2 * i as u32, u32::from(*v))?;
            }
            Ok(())
        }
    }

    #[test]
    fn bootloader_sets_only_the_stock_fast_bit_and_commits_it() {
        let mut map = MockRegmap::default();
        map.0.regs.insert(0x2c, 0xc5bf);
        map.mark_bootloader(b"bootloader").unwrap();
        assert_eq!(
            map.0.log,
            [
                Access::Read(0x2c, Ok(0xc5bf)),
                Access::Write(0x2c, 0xe5bf),
                Access::Write(0x3a, 1),
                Access::Read(0, Ok(0)),
                Access::Read(0x2c, Ok(0xe5bf)),
            ]
        );
    }

    #[test]
    fn unrelated_reboots_leave_all_rtc_state_untouched() {
        let mut map = MockRegmap::default();
        for cmd in [
            &b""[..],
            b"shell",
            b"recovery",
            b"fastboot",
            b"bootloader-extra",
            b"kpoc",
        ] {
            map.mark_bootloader(cmd).unwrap();
        }
        assert!(map.0.log.is_empty());
    }

    #[test]
    fn bootloader_reports_lost_writes_and_bus_errors() {
        let mut map = MockRegmap::default();
        map.0.script(PDN1 as _, [Ok(0), Ok(0)]);
        assert_eq!(map.mark_bootloader(b"bootloader"), Err(HwError::Io));
        map.0.script(BBPU as _, [Err(HwError::Timeout)]);
        assert_eq!(map.mark_bootloader(b"bootloader"), Err(HwError::Timeout));
    }

    #[test]
    fn epoch_leap_days_and_upper_boundary() {
        let start = decode([0, 0, 0, 1, 0, 1, 0]);
        assert_eq!(
            (start.tm_year, start.tm_mon, start.tm_wday, start.tm_yday),
            (68, 0, 1, 1)
        );
        assert_eq!(encode(&start), Ok([0, 0, 0, 1, 2, 1, 0]));
        let end = decode([59, 59, 23, 31, 0, 12, 127]);
        assert_eq!((end.tm_year, end.tm_yday), (195, 365));
        for year in 68..=195 {
            let leap = Time {
                tm_year: year,
                tm_mon: 1,
                tm_mday: 29,
                ..start
            };
            assert_eq!(encode(&leap).is_ok(), year % 4 == 0);
            let march = Time {
                tm_mday: 1,
                tm_mon: 2,
                ..leap
            };
            assert_eq!(
                decode(encode(&march).unwrap()).tm_yday,
                60 + i32::from(year % 4 == 0)
            );
        }
        for year in [67, 196] {
            assert_eq!(
                encode(&Time {
                    tm_year: year,
                    ..start
                }),
                Err(HwError::Range)
            );
        }
        assert_eq!(decode([0; 7]).tm_yday, -1);
        assert_eq!(encode(&Time { tm_sec: 60, ..end }), Err(HwError::Invalid));
    }

    #[test]
    fn disarm_commit_drain_rearm_and_one_shot() {
        let mut map = MockRegmap::default();
        map.write_fields(AL_SEC, &[0xffff; 7]).unwrap();
        map.0.regs.extend([(4, 0x81), (0x2e, 0x11)]);
        map.0.script(2, [Ok(1), Ok(1), Ok(0)]);
        let t = decode([1, 2, 3, 4, 5, 6, 7]);
        map.alarm(&t, true).unwrap();
        assert_eq!(map.read_alarm(), Ok((true, false, t)));
        assert_eq!(map.0.regs[&0x20], 0xffff);
        assert_eq!(map.0.regs[&0x18], 0xffc1);
        assert_eq!(map.0.regs[&8], 0x10);
        assert_eq!(map.0.regs[&0x2e], 1);
        let log: std::vec::Vec<_> = map
            .0
            .log
            .iter()
            .filter(|a| matches!(a, Access::Write(4 | 0x3a, _) | Access::Read(2, _)))
            .collect();
        assert_eq!(
            log,
            [
                &Access::Write(4, 0x80),
                &Access::Write(0x3a, 1),
                &Access::Read(2, Ok(1)),
                &Access::Write(4, 0x85),
                &Access::Write(0x3a, 1)
            ]
        );
        assert_eq!(map.irq(), Ok(Some(Ok(()))));
        assert_eq!(map.0.regs[&4], 0x80);
        assert_eq!(map.irq(), Ok(None));
    }

    #[test]
    fn rollover_and_io_failures() {
        let mut map = MockRegmap::default();
        let t = decode([0, 1, 0, 1, 0, 1, 0]);
        map.set_time(&t).unwrap();
        map.0.script(10, [Ok(59), Ok(0)]);
        assert_eq!(map.time(), Ok(t));
        map.0.script(2, [Err(HwError::Io), Ok(1)]);
        assert_eq!(map.irq(), Err(HwError::Io));
        map.0.script(0, [Err(HwError::Io)]);
        assert_eq!(map.irq(), Ok(Some(Err(HwError::Io))));
    }
}
