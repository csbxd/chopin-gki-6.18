// SPDX-License-Identifier: GPL-2.0-only
#![forbid(unsafe_code)]
//! MT6893 scanner. The board wires only row zero, columns zero and one.
use crate::hw_traits::Delay;
/// Linux key codes in matrix bit order.
pub const KEYS: [u32; 2] = [115, 114];
/// Minimum byte length including the enable halfword.
pub const WINDOW: usize = 0x26;
/// Halfword accesses to word-spaced scanner registers.
pub trait Scanner {
    /// Read a halfword at a byte offset.
    fn read16(&mut self, offset: usize) -> u16;
    /// Write a halfword at a byte offset.
    fn write16(&mut self, offset: usize, value: u16);
}
#[derive(Default)]
/// Previously pressed keys for edge reporting.
pub struct Matrix {
    pressed: u16,
}
impl Matrix {
    /// Enable the scanner with the board debounce interval.
    pub fn start(io: &mut impl Scanner, delay: &mut impl Delay) {
        io.write16(0x18, 0x400);
        io.write16(0x24, 1);
        io.read16(0x24);
        delay.delay_us(50_000);
    }
    /// Acknowledge the full matrix and report wired key changes.
    pub fn scan(&mut self, io: &mut impl Scanner, mut report: impl FnMut(u32, bool)) {
        let next = !io.read16(4) & 3;
        // All five reads are required to acknowledge the interrupt.
        for offset in [8, 12, 16, 20] {
            io.read16(offset);
        }
        for (bit, key) in KEYS.into_iter().enumerate() {
            let mask = 1 << bit;
            if (self.pressed ^ next) & mask != 0 {
                report(key, next & mask != 0);
            }
        }
        self.pressed = next;
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::hw_traits::Mmio;
    use crate::mock::{Access, MockDelay, MockMmio};
    impl Scanner for MockMmio {
        fn read16(&mut self, r: usize) -> u16 {
            self.read32(r).unwrap() as u16
        }
        fn write16(&mut self, r: usize, v: u16) {
            self.write32(r, v.into()).unwrap()
        }
    }
    #[test]
    fn startup_and_ack() {
        let mut io = MockMmio::default();
        let mut delay = MockDelay::default();
        Matrix::start(&mut io, &mut delay);
        assert_eq!(delay.elapsed_us, 50000);
        assert_eq!(
            io.log,
            [
                Access::Write(24, 1024),
                Access::Write(36, 1),
                Access::Read(36, Ok(1))
            ]
        );
        Matrix::default().scan(&mut io, |_, _| {});
        assert_eq!(
            io.log[3..],
            [4, 8, 12, 16, 20].map(|r| Access::Read(r, Ok(0)))
        );
    }
    #[test]
    fn active_low_edges_only() {
        let mut io = MockMmio::default();
        let mut keys = Matrix::default();
        let mut log = std::vec::Vec::new();
        for v in [0xffff, 2, 0xfffe, 0, 1, 3] {
            io.regs.insert(4, v);
            keys.scan(&mut io, |k, p| log.push((k, p)));
        }
        assert_eq!(log, [(115, true), (114, true), (115, false), (114, false)]);
    }
}
