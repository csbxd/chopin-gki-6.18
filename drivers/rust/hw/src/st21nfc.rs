// SPDX-License-Identifier: GPL-2.0-only
#![forbid(unsafe_code)]
//! ST21NFC HAL framing and active-high READY protocol.
use crate::hw_traits::{Delay, HwError, HwResult, I2cBus};
use core::sync::atomic::{AtomicBool, Ordering};
/// Largest NCI packet accepted by the HAL.
pub const MAX: usize = 260;
/// Bus address of the NFC controller.
pub const ADDR: u16 = 8;
/// Legacy and current encodings normalize to these operations.
#[derive(Debug, PartialEq, Eq)]
pub enum Command {
    /// Read READY.
    Ready,
    /// Reset and wait for firmware startup.
    Reset,
    /// Select rising edge or high level.
    Trigger(bool),
    /// Return current Linux trigger.
    Get,
    /// Bootstrap pin sequence.
    Recovery,
    /// Acknowledge the HAL's eSE notification.
    Notify,
}
/// Reject wrong size and direction bits even for known numbers.
pub fn decode(cmd: u32) -> Option<Command> {
    use Command::*;
    Some(match cmd {
        0xea01 | 0x8004ea01 => Ready,
        0xea02 | 0x8004ea02 => Reset,
        0xea03 | 0x8004ea03 => Trigger(true),
        0xea05 | 0x8004ea05 => Trigger(false),
        0xea07 | 0x8004ea07 => Get,
        0xea08 | 0x8004ea08 => Recovery,
        0x4004ea09 => Notify,
        _ => return None,
    })
}
/// Atomic because the hard IRQ races with poll and read.
#[derive(Default)]
pub struct ReadyIrq(AtomicBool);
impl ReadyIrq {
    /// True if poll is waiting for the next response.
    pub fn armed(&self) -> bool {
        self.0.load(Ordering::Acquire)
    }
    /// Only one caller owns the transition to masked.
    pub fn mask(&self) -> bool {
        self.0.swap(false, Ordering::AcqRel)
    }
    /// Close the edge race by sampling again immediately after enabling.
    pub fn poll(&self, mut sample: impl FnMut() -> i32, mut gate: impl FnMut(bool)) -> i32 {
        let mut value = sample();
        if value == 0 && !self.0.swap(true, Ordering::AcqRel) {
            gate(true);
            value = sample();
        }
        if value != 0 && self.mask() {
            gate(false)
        }
        value
    }
}
/// Wake depth belongs to PM, independently of the IRQ handler's mask.
#[derive(Default)]
pub struct Wake(bool);

impl Wake {
    /// An IRQ may consume READY during suspend. Resume still owes a disable.
    pub fn update(&mut self, sleep: bool, line: &ReadyIrq, gate: impl FnOnce(bool) -> i32) -> i32 {
        let on = sleep && line.armed();
        if self.0 == on {
            return 0;
        }
        let rc = gate(on);
        if rc == 0 {
            self.0 = on;
        }
        rc
    }
}

/// The HAL expects idle octets without a bus transaction when READY is low.
pub fn receive(bus: &mut impl I2cBus, ready: bool, buf: &mut [u8]) -> HwResult {
    if buf.len() > MAX {
        return Err(HwError::Invalid);
    }
    if ready {
        bus.write_read(ADDR, &[], buf)
    } else {
        buf.fill(0x7e);
        Ok(())
    }
}
/// Send once. Android owns retry policy.
pub fn send(bus: &mut impl I2cBus, buf: &[u8]) -> HwResult {
    if buf.len() > MAX {
        return Err(HwError::Errno(-90));
    }
    bus.write(ADDR, buf)
}
/// Reset stays masked through the final startup interval.
pub fn reset(mut set: impl FnMut(bool), d: &mut impl Delay) {
    for (value, ms) in [(false, 20), (true, 10), (false, 20), (true, 230)] {
        set(value);
        d.delay_us(ms * 1000)
    }
}
/// Drive READY during bootstrap and restore its input direction.
pub fn recover(
    mut reset: impl FnMut(bool),
    mut ready: impl FnMut(Option<bool>) -> HwResult,
    d: &mut impl Delay,
) -> HwResult {
    reset(false);
    d.delay_us(10000);
    if let Err(e) = ready(Some(true)) {
        reset(true);
        return Err(e);
    }
    d.delay_us(10000);
    reset(true);
    d.delay_us(20000);
    for v in [false, true, false] {
        if let Err(e) = ready(Some(v)) {
            let _ = ready(None);
            return Err(e);
        }
        d.delay_us(20000)
    }
    ready(None)
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{MockDelay, MockI2c};
    use std::{vec, vec::Vec};
    #[test]
    fn encodings() {
        for nr in [1, 2, 3, 5, 7, 8] {
            assert_eq!(decode(0xea00 | nr), decode(0x8004ea00 | nr));
            assert!(decode(0xea00 | nr).is_some());
        }
        assert_eq!(decode(0x4004ea09), Some(Command::Notify));
        assert_eq!(decode(0xea09), None);
        assert_eq!(decode(0x8001ea02), None);
    }
    #[test]
    fn idle_and_bus() {
        let mut b = MockI2c::default();
        let mut buf = [0; 3];
        receive(&mut b, false, &mut buf).unwrap();
        assert_eq!(buf, [126; 3]);
        assert!(b.log.is_empty());
        b.replies.extend([Ok(vec![1, 2, 3]), Err(HwError::Timeout)]);
        receive(&mut b, true, &mut buf).unwrap();
        assert_eq!(buf, [1, 2, 3]);
        assert_eq!(send(&mut b, &buf), Err(HwError::Timeout));
        assert!(send(&mut b, &[0; 261]).is_err());
        assert_eq!(b.log, [(8, vec![], 3), (8, vec![1, 2, 3], 0)]);
    }
    #[test]
    fn edge_during_enable() {
        let irq = ReadyIrq::default();
        let mut log = Vec::new();
        assert_eq!(irq.poll(|| i32::from(irq.armed()), |on| log.push(on)), 1);
        assert_eq!(log, [true, false]);
        assert!(!irq.mask());
    }
    #[test]
    fn mask_once() {
        let irq = ReadyIrq::default();
        irq.poll(|| 0, |on| assert!(on));
        irq.poll(|| 0, |_| panic!());
        assert!(irq.mask());
        assert!(!irq.mask());
    }
    #[test]
    fn startup() {
        let mut d = MockDelay::default();
        let mut log = Vec::new();
        reset(|v| log.push(v), &mut d);
        assert_eq!(log, [false, true, false, true]);
        assert_eq!(d.elapsed_us, 280000);
    }
    #[test]
    fn recovery() {
        let mut d = MockDelay::default();
        let mut log = Vec::new();
        recover(
            |_| {},
            |v| {
                log.push(v);
                Ok(())
            },
            &mut d,
        )
        .unwrap();
        assert_eq!(
            log,
            [Some(true), Some(false), Some(true), Some(false), None]
        );
        assert_eq!(d.elapsed_us, 100000);
    }

    #[test]
    fn wake_depth_survives_irq_and_failed_enable() {
        let mut wake = Wake::default();
        let irq = ReadyIrq::default();
        wake.update(true, &irq, |_| panic!());
        irq.poll(|| 0, |_| {});
        assert_eq!(wake.update(true, &irq, |_| -5), -5);
        wake.update(false, &irq, |_| panic!());
        let mut log = Vec::new();
        wake.update(true, &irq, |v| {
            log.push(v);
            0
        });
        assert!(irq.mask());
        wake.update(false, &irq, |v| {
            log.push(v);
            0
        });
        wake.update(false, &irq, |_| panic!());
        assert_eq!(log, [true, false]);
    }
}
