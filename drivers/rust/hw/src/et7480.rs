// SPDX-License-Identifier: GPL-2.0-only
#![forbid(unsafe_code)]
//! ET7480 and DIO4480 analog switch routing.
use crate::hw_traits::{Delay, HwError, HwResult, I2cBus};
const SW_EN: u8 = 0x04;
const SW_SEL: u8 = 0x05;
const SW_STAT0: u8 = 0x06;
const FUNCTION: u8 = 0x12;
const JACK: u8 = 0x17;
const RESET: u8 = 0x1e;
const CURRENT_SOURCE: u8 = 0x1f;
const ID: u8 = 0x00;
const ET7480_ID: u8 = 0x88;
const DIO4480_ID: u8 = 0xf1;

const ADDR: u16 = 0x42;
fn read(b: &mut impl I2cBus, r: u8) -> HwResult<u8> {
    let mut v = [0];
    b.write_read(ADDR, &[r], &mut v)?;
    Ok(v[0])
}
fn route(b: &mut impl I2cBus, d: &mut impl Delay, sel: u8, en: u8) -> HwResult {
    b.write(ADDR, &[SW_EN, 0x80])?;
    b.write(ADDR, &[SW_SEL, sel])?;
    d.delay_us(50);
    b.write(ADDR, &[SW_EN, en])
}
fn reset(b: &mut impl I2cBus, d: &mut impl Delay) -> HwResult {
    b.write(ADDR, &[RESET, 1])?;
    d.delay_us(1000);
    Ok(())
}
/// Model names start with a whole audio token.
pub fn is_audio(name: &[u8]) -> bool {
    name.split(u8::is_ascii_whitespace).find(|x| !x.is_empty()) == Some(&b"audio"[..])
}
/// Detect the variant and initialize the ET timing and current source.
pub fn init(b: &mut impl I2cBus) -> HwResult<Switch> {
    let id = read(b, ID)?;
    match id {
        ET7480_ID => {
            for r in 8..=16 {
                b.write(ADDR, &[r, 0])?
            }
            b.write(ADDR, &[CURRENT_SOURCE, 7])?
        }
        DIO4480_ID => {}
        _ => return Err(HwError::NoDev),
    }
    Ok(Switch {
        dio: id == DIO4480_ID,
        automatic: false,
        plugged: false,
    })
}
/// Report the accessory orientation.
pub fn direction(b: &mut impl I2cBus) -> HwResult<i32> {
    Ok(i32::from(read(b, JACK)? == 4))
}
/// Convert the hardware status nibble to SWITCH_STATUS.
pub fn status(b: &mut impl I2cBus) -> i32 {
    match read(b, SW_STAT0).map(|v| v & 15) {
        Ok(0) => 1,
        Ok(5) => 2,
        Ok(10) => 3,
        _ => 0,
    }
}
/// State shared by the Type-C worker and exported switch API.
pub struct Switch {
    dio: bool,
    automatic: bool,
    plugged: bool,
}
impl Switch {
    /// True after accessory detection has completed.
    pub fn plugged(&self) -> bool {
        self.plugged
    }
    /// Delay for the pending jack check, in milliseconds.
    pub fn detect_ms(&self) -> Option<u32> {
        self.automatic.then_some(if self.dio { 1000 } else { 200 })
    }
    /// Restore USB or start jack detection. Disconnect is reported before routing.
    pub fn apply(
        &mut self,
        b: &mut impl I2cBus,
        d: &mut impl Delay,
        audio: bool,
        mut report: impl FnMut(bool),
    ) -> HwResult {
        self.automatic = false;
        if !audio && self.plugged {
            self.plugged = false;
            report(false);
        }
        if self.dio {
            reset(b, d)?
        } else if audio {
            route(b, d, 0, 0x9f)?
        } else {
            b.write(ADDR, &[FUNCTION, 0x48])?
        }
        if !audio {
            return route(b, d, 0x18, 0x98);
        }
        b.write(ADDR, &[FUNCTION, 0x49])?;
        self.automatic = true;
        if !self.dio && !self.plugged {
            self.plugged = true;
            report(true);
        }
        Ok(())
    }
    /// Finish variant-specific three-pole detection while still connected.
    pub fn detect(
        &mut self,
        b: &mut impl I2cBus,
        d: &mut impl Delay,
        mut report: impl FnMut(bool),
    ) -> HwResult {
        if !self.automatic {
            return Ok(());
        }
        let irq = read(b, 0x18)?;
        let jack = read(b, JACK)?;
        if self.dio {
            if jack == 1 {
                reset(b, d)?;
                route(b, d, 0, 0x9f)?;
            }
            d.delay_us(20000);
            if !self.plugged {
                self.plugged = true;
                report(true);
            }
        } else if irq & 4 != 0 && jack & 2 != 0 {
            let sel = read(b, SW_SEL)?;
            let en = read(b, SW_EN)?;
            route(b, d, sel & !2, en | 2)?;
        }
        Ok(())
    }
}
/// Route microphone or DisplayPort lines for the legacy event API.
pub fn event(b: &mut impl I2cBus, d: &mut impl Delay, event: i32) -> HwResult<i32> {
    let (sel, en) = match event {
        0 => (read(b, SW_SEL)? ^ 7, 0x9f),
        1 => (0x18, 0xf8),
        2 => (0x78, 0xf8),
        _ => return Err(HwError::Invalid),
    };
    route(b, d, sel, en)?;
    Ok(i32::from(event == 0))
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{MockDelay, MockI2c};
    use std::{vec, vec::Vec};
    #[test]
    fn model() {
        assert!(is_audio(b" audio "));
        assert!(!is_audio(b"audio2"));
        assert!(!is_audio(b""));
    }
    #[test]
    fn initialize_and_route() {
        let mut b = MockI2c::default();
        let mut d = MockDelay::default();
        b.replies.push_back(Ok(vec![0x88]));
        b.replies.extend([const { Ok(Vec::new()) }; 18]);
        let mut sw = init(&mut b).unwrap();
        let mut log = Vec::new();
        for on in [true, false] {
            sw.apply(&mut b, &mut d, on, |p| log.push(p)).unwrap();
        }
        assert_eq!(log, [true, false]);
        assert_eq!(b.log[10].1, [31, 7]);
        assert_eq!(b.log[12].1, [5, 0]);
        assert_eq!(b.log[18].1, [4, 0x98]);
        assert_eq!(d.elapsed_us, 100);
    }
    #[test]
    fn dio_defers_notification() {
        let mut b = MockI2c::default();
        let mut d = MockDelay::default();
        b.replies.extend([
            Ok(vec![0xf1]),
            Ok(vec![]),
            Ok(vec![]),
            Ok(vec![0]),
            Ok(vec![0]),
        ]);
        let mut sw = init(&mut b).unwrap();
        sw.apply(&mut b, &mut d, true, |_| panic!()).unwrap();
        assert_eq!(sw.detect_ms(), Some(1000));
        sw.detect(&mut b, &mut d, |p| assert!(p)).unwrap();
        assert!(sw.plugged());
        assert_eq!(d.elapsed_us, 21000);
    }
    #[test]
    fn swap_and_failure() {
        let mut b = MockI2c::default();
        let mut d = MockDelay::default();
        b.replies.extend([
            Ok(vec![6]),
            Ok(vec![]),
            Ok(vec![]),
            Ok(vec![]),
            Err(HwError::Again),
        ]);
        assert_eq!(event(&mut b, &mut d, 0), Ok(1));
        assert_eq!(b.log[2].1, [5, 1]);
        assert_eq!(event(&mut b, &mut d, 1), Err(HwError::Again));
        assert_eq!(d.elapsed_us, 50);
    }

    #[test]
    fn three_pole_routing_and_stale_detection() {
        let mut sw = Switch {
            dio: false,
            automatic: true,
            plugged: true,
        };
        let mut bus = MockI2c::default();
        let mut delay = MockDelay::default();
        bus.replies
            .extend([Ok(vec![4]), Ok(vec![2]), Ok(vec![7]), Ok(vec![0x9d])]);
        bus.replies.extend([const { Ok(Vec::new()) }; 7]);
        sw.detect(&mut bus, &mut delay, |_| panic!()).unwrap();
        assert_eq!(bus.log[5].1, [SW_SEL, 5]);
        assert_eq!(bus.log[6].1, [SW_EN, 0x9f]);
        sw.apply(&mut bus, &mut delay, false, |on| assert!(!on))
            .unwrap();
        sw.detect(&mut bus, &mut delay, |_| panic!()).unwrap();
        assert_eq!(bus.log.len(), 11);
        assert_eq!(sw.detect_ms(), None);
    }
}
