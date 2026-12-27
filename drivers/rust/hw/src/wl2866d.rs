// SPDX-License-Identifier: GPL-2.0-only
//! Dual WL2866D output voltage and ownership policy.
#![forbid(unsafe_code)]

use crate::hw_traits::{HwError, HwResult, I2cBus};

const ENABLE: u8 = 0x0e;
const VSEL: u8 = 0x03;
const OVERFLOW: HwError = HwError::Errno(-75);

#[derive(Clone, Copy, Default)]
struct Rail {
    helper: u32,
    framework: bool,
    skip_first_disable: bool,
}

/// Four outputs at a single bus address, indexed from zero.
pub struct Outputs {
    addr: u16,
    rails: [Rail; 4],
}

fn curve(index: usize) -> HwResult<(u32, u32, u32)> {
    match index {
        0 | 1 => Ok((600_000, 6_000, 1_200_000)),
        2 | 3 => Ok((1_200_000, 12_500, 2_800_000)),
        _ => Err(HwError::Invalid),
    }
}

/// Decode a voltage selector in microvolts, including the reset default.
pub fn voltage(index: usize, selector: u8) -> HwResult<u32> {
    let (base, step, default) = curve(index)?;
    Ok(if selector == 0 {
        default
    } else {
        base + u32::from(selector) * step
    })
}

/// Choose the lowest explicit setting in the inclusive microvolt range.
pub fn select(index: usize, min: u32, max: u32) -> HwResult<u8> {
    let (base, step, _) = curve(index)?;
    // Code 0 means factory default. Select an explicit voltage for set_voltage.
    let code = min.saturating_sub(base).div_ceil(step).max(1);
    let code = u8::try_from(code).map_err(|_| HwError::Invalid)?;
    if voltage(index, code)? > max {
        return Err(HwError::Invalid);
    }
    Ok(code)
}

fn read(bus: &mut impl I2cBus, addr: u16, reg: u8) -> HwResult<u8> {
    let mut value = [0];
    bus.write_read(addr, &[reg], &mut value)?;
    Ok(value[0])
}

impl Outputs {
    /// Check communication, configure current limits and record LK ownership.
    pub fn probe(bus: &mut impl I2cBus, addr: u16, second: bool) -> HwResult<Self> {
        read(bus, addr, 0)?;
        bus.write(addr, &[2, 0xff])?;
        let mut rails = [Rail::default(); 4];
        rails[1].skip_first_disable = second;
        Ok(Self { addr, rails })
    }

    /// Read the raw selector.
    pub fn get_sel(&self, bus: &mut impl I2cBus, index: usize) -> HwResult<u8> {
        curve(index)?;
        read(bus, self.addr, VSEL + index as u8)
    }
    /// Write the raw selector.
    pub fn set_sel(&self, bus: &mut impl I2cBus, index: usize, code: u8) -> HwResult {
        curve(index)?;
        bus.write(self.addr, &[VSEL + index as u8, code])
    }
    /// Return the regulator vote independent of helper users.
    pub fn framework(&self, index: usize) -> HwResult<bool> {
        Ok(self.rails.get(index).ok_or(HwError::Invalid)?.framework)
    }

    // Commit votes only after the hardware transition succeeds. Framework
    // votes are already reference counted by Linux; helpers vote per caller.
    fn commit(&mut self, bus: &mut impl I2cBus, index: usize, next: Rail) -> HwResult {
        let old = self.rails.get_mut(index).ok_or(HwError::Invalid)?;
        let enabled = next.helper != 0 || next.framework;
        if enabled != (old.helper != 0 || old.framework) {
            let bits = read(bus, self.addr, ENABLE)?;
            let mask = 1u8 << index;
            let value = if enabled { bits | mask } else { bits & !mask };
            if value != bits {
                bus.write(self.addr, &[ENABLE, value])?;
            }
        }
        *old = next;
        Ok(())
    }

    /// Acquire or release one camera or display helper reference.
    pub fn helper_vote(&mut self, bus: &mut impl I2cBus, index: usize, on: bool) -> HwResult {
        let mut rail = *self.rails.get(index).ok_or(HwError::Invalid)?;
        if on {
            rail.helper = rail.helper.checked_add(1).ok_or(OVERFLOW)?;
        } else if rail.helper == 0 {
            // An unbalanced release must never turn off a bootloader rail.
            rail.skip_first_disable = false;
        } else {
            rail.helper -= 1;
        }
        self.commit(bus, index, rail)
    }

    /// Set the regulator vote, respecting boot display handoff.
    pub fn regulator_vote(&mut self, bus: &mut impl I2cBus, index: usize, on: bool) -> HwResult {
        let mut rail = *self.rails.get(index).ok_or(HwError::Invalid)?;
        if !on && rail.skip_first_disable {
            // LK supplies the panel at 1.2 V from WL2866D2 DVDD2 until DRM binds.
            rail.skip_first_disable = false;
        } else {
            rail.framework = on;
        }
        self.commit(bus, index, rail)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::MockI2c;
    use std::vec;

    fn chip(second: bool) -> (Outputs, MockI2c) {
        let mut bus = MockI2c::default();
        bus.replies.extend([Ok(vec![0x66]), Ok(vec![])]);
        let outputs = Outputs::probe(&mut bus, 0x28, second).unwrap();
        assert_eq!(bus.log, [(0x28, vec![0], 1), (0x28, vec![2, 0xff], 0)]);
        bus.log.clear();
        (outputs, bus)
    }

    #[test]
    fn all_selectors_and_registers_on_both_chips() {
        for second in [false, true] {
            let (out, mut bus) = chip(second);
            for i in 0..4 {
                let (base, step, default) = if i < 2 {
                    (600_000, 6000, 1_200_000)
                } else {
                    (1_200_000, 12500, 2_800_000)
                };
                for code in 0u8..=255 {
                    let v = if code == 0 {
                        default
                    } else {
                        base + step * u32::from(code)
                    };
                    assert_eq!(voltage(i, code), Ok(v));
                    if code != 0 {
                        assert_eq!(select(i, v - step + 1, v), Ok(code));
                        assert_eq!(select(i, v - step + 1, v - 1), Err(HwError::Invalid));
                    }
                    bus.replies.extend([Ok(vec![]), Ok(vec![code])]);
                    out.set_sel(&mut bus, i, code).unwrap();
                    assert_eq!(out.get_sel(&mut bus, i), Ok(code));
                    let reg = 3 + i as u8;
                    assert_eq!(bus.log, [(0x28, vec![reg, code], 0), (0x28, vec![reg], 1)]);
                    bus.log.clear();
                }
                assert_eq!(select(i, u32::MAX, u32::MAX), Err(HwError::Invalid));
            }
        }
        assert_eq!(select(1, 1_200_000, 1_200_000), Ok(100));
        assert_eq!(voltage(4, 0), Err(HwError::Invalid));
    }

    #[test]
    fn balanced_helper_and_framework_votes_preserve_other_outputs() {
        for second in [false, true] {
            for i in 0..4 {
                let (mut out, mut bus) = chip(second);
                let active = 0xf0 | (1 << i);
                bus.replies
                    .extend([Ok(vec![0xf0]), Ok(vec![]), Ok(vec![active]), Ok(vec![])]);
                out.helper_vote(&mut bus, i, true).unwrap();
                out.helper_vote(&mut bus, i, true).unwrap();
                out.regulator_vote(&mut bus, i, true).unwrap();
                for _ in 0..2 {
                    out.helper_vote(&mut bus, i, false).unwrap();
                }
                assert_eq!(bus.log.len(), 2);
                out.regulator_vote(&mut bus, i, false).unwrap();
                if second && i == 1 {
                    assert_eq!(bus.log.len(), 2);
                    out.regulator_vote(&mut bus, i, false).unwrap();
                }
                assert!(!out.framework(i).unwrap());
                out.helper_vote(&mut bus, i, false).unwrap();
                out.regulator_vote(&mut bus, i, false).unwrap();
                assert_eq!(
                    bus.log,
                    [
                        (0x28, vec![14], 1),
                        (0x28, vec![14, active], 0),
                        (0x28, vec![14], 1),
                        (0x28, vec![14, 0xf0], 0)
                    ]
                );
            }
        }
    }

    #[test]
    fn panel_takes_over_lk_dvdd2_without_a_glitch_and_releases_on_first_blank() {
        let (mut out, mut bus) = chip(true);
        // Other camera rails are already on. Adoption must not pulse the
        // enable bit, and each blank must only switch DVDD2.
        bus.replies.extend([
            Ok(vec![0x0f]),
            Ok(vec![0x0f]),
            Ok(vec![]),
            Ok(vec![0x0d]),
            Ok(vec![]),
            Ok(vec![0x0f]),
            Ok(vec![]),
        ]);
        for on in [true, false, true, false] {
            out.helper_vote(&mut bus, 1, on).unwrap();
        }
        assert_eq!(
            bus.log,
            [
                (0x28, vec![14], 1),
                (0x28, vec![14], 1),
                (0x28, vec![14, 0x0d], 0),
                (0x28, vec![14], 1),
                (0x28, vec![14, 0x0f], 0),
                (0x28, vec![14], 1),
                (0x28, vec![14, 0x0d], 0),
            ]
        );
    }

    #[test]
    fn handoff_overflow_and_io_failures_are_non_destructive() {
        let (mut out, mut bus) = chip(true);
        out.helper_vote(&mut bus, 1, false).unwrap();
        out.helper_vote(&mut bus, 1, false).unwrap();
        out.rails[0].helper = u32::MAX;
        assert_eq!(out.helper_vote(&mut bus, 0, true), Err(OVERFLOW));
        assert!(bus.log.is_empty());
        bus.replies.extend([
            Err(HwError::Io),
            Ok(vec![0]),
            Err(HwError::Busy),
            Ok(vec![2]),
            Ok(vec![2]),
            Err(HwError::Io),
        ]);
        for e in [HwError::Io, HwError::Busy] {
            assert_eq!(out.helper_vote(&mut bus, 1, true), Err(e));
            assert_eq!(out.rails[1].helper, 0);
        }
        out.helper_vote(&mut bus, 1, true).unwrap();
        assert_eq!(out.helper_vote(&mut bus, 1, false), Err(HwError::Io));
        assert_eq!(out.rails[1].helper, 1);
    }
}
