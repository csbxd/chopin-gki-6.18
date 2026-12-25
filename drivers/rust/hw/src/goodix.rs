// SPDX-License-Identifier: GPL-2.0-only
#![forbid(unsafe_code)]
//! Goodix side sensor and MT6360 VFP rail.
use crate::hw_traits::{Delay, HwError, HwResult, I2cBus};
/// Netlink protocol returned to the HAL.
pub const ROUTE: u8 = 29;
/// Initialize the Android HAL with read-write direction.
pub const IO_INIT: u32 = 0xc001_6700;
/// End the current session.
pub const IO_EXIT: u32 = 0x6701;
/// Pulse sensor reset.
pub const IO_RESET: u32 = 0x6702;
/// Enable interrupt reports.
pub const IO_IRQ_ON: u32 = 0x6703;
/// Mask interrupt reports.
pub const IO_IRQ_OFF: u32 = 0x6704;
/// Acquire the SPI clock.
pub const IO_CLK_ON: u32 = 0x4004_6705;
/// Release the SPI clock.
pub const IO_CLK_OFF: u32 = 0x6706;
/// Check power and reset.
pub const IO_POWER_ON: u32 = 0x6707;
/// Leave the always-on rail powered.
pub const IO_POWER_OFF: u32 = 0x6708;
/// Mask reports during sleep.
pub const IO_SLEEP: u32 = 0x670a;
/// Query firmware status.
pub const IO_FW: u32 = 0x8001_670b;
/// Accept the eight-byte chip record.
pub const IO_CHIP: u32 = 0x4008_670d;
/// MT6360 LDO address.
pub const VFP_ADDR: u8 = 0x64;
const VFP_CTRL: u8 = 0x17;
const VFP_VSEL: u8 = 0x1b;
const VFP_3V3: u8 = 0xd0;
const VFP_ENABLE: u8 = 1 << 6;
const VFP_GOOD: u8 = 1 << 2;
/// Read-only initialization encoding used by the C driver.
pub const IO_INIT_READ: u32 = 0x8001_6700;
/// Fingerprint IRQ event.
pub const GF_NETLINK_IRQ: u8 = 1;
/// Display power-down event.
pub const GF_NETLINK_SCREEN_OFF: u8 = 2;
/// Display power-up event.
pub const GF_NETLINK_SCREEN_ON: u8 = 3;
/// Completed DPMS transition.
pub const MI_DISP_DPMS_EVENT: usize = 1;
/// Active display.
pub const MI_DISP_DPMS_ON: i32 = 0;
/// Powered-down display.
pub const MI_DISP_DPMS_POWERDOWN: i32 = 5;
/// Zero-padded Android event size.
pub const NLMSG_PAYLOAD: usize = 16;

fn crc8_msb(data: &[u8]) -> u8 {
    let mut crc = 0u8;
    for byte in data {
        crc ^= *byte;
        for _ in 0..8 {
            crc = if crc & 0x80 != 0 {
                (crc << 1) ^ 0x07
            } else {
                crc << 1
            };
        }
    }
    crc
}

/// Validate the boot voltage before switching LDO1 to 3.3 V.
pub fn prepare(bus: &mut impl I2cBus, delay: &mut impl Delay) -> HwResult {
    fn read(bus: &mut impl I2cBus, reg: u8) -> HwResult<u8> {
        let mut data = [0; 2];
        bus.write_read(VFP_ADDR.into(), &[reg], &mut data)?;
        if crc8_msb(&[VFP_ADDR << 1 | 1, reg, data[0]]) != data[1] {
            return Err(HwError::Errno(-74));
        }
        Ok(data[0])
    }
    fn write(bus: &mut impl I2cBus, r: u8, v: u8) -> HwResult {
        bus.write(
            VFP_ADDR.into(),
            &[r, v, crc8_msb(&[VFP_ADDR << 1, r, v]), 0],
        )
    }
    let ctrl = read(bus, VFP_CTRL)?;
    let sel = read(bus, VFP_VSEL)?;
    if sel != VFP_3V3 {
        if !(0x3a..=0x40).contains(&sel) {
            return Err(HwError::Range);
        }
        write(bus, VFP_VSEL, VFP_3V3)?;
    }
    if ctrl & VFP_ENABLE == 0 {
        write(bus, VFP_CTRL, ctrl | VFP_ENABLE)?;
    }
    delay.delay_us(3000);
    let sel = read(bus, VFP_VSEL)?;
    let ctrl = read(bus, VFP_CTRL)?;
    if sel != VFP_3V3 || ctrl & (VFP_GOOD | VFP_ENABLE) != (VFP_GOOD | VFP_ENABLE) {
        return Err(HwError::Io);
    }
    Ok(())
}
/// Apply the power-up or ordinary reset sequence.
pub fn pulse(power: bool, mut reset: impl FnMut(bool), delay: &mut impl Delay) {
    reset(true);
    delay.delay_us(if power { 15000 } else { 5000 });
    reset(false);
    delay.delay_us(60000);
}
// HAL commands are level requests. Hold at most one Linux reference per gate.
#[derive(Default)]
/// IRQ, clock and wake ownership under the ioctl mutex.
pub struct Gates {
    enabled: bool,
    clocked: bool,
    wake: bool,
}
impl Gates {
    /// Apply only real changes to the interrupt mask.
    pub fn irq(&mut self, on: bool, apply: impl FnOnce(bool)) {
        if self.enabled != on {
            apply(on);
            self.enabled = on;
        }
    }
    /// Balance prepare and disable even after failed prepares.
    pub fn clock(&mut self, on: bool, apply: impl FnOnce(bool) -> i32) -> i32 {
        change(&mut self.clocked, on, apply)
    }
    /// Arm wake only while reports are enabled and unwind on resume.
    pub fn suspend(&mut self, sleep: bool, apply: impl FnOnce(bool) -> i32) -> i32 {
        change(&mut self.wake, sleep && self.enabled, apply)
    }
}
fn change(flag: &mut bool, want: bool, apply: impl FnOnce(bool) -> i32) -> i32 {
    if want == *flag {
        return 0;
    }
    let rc = apply(want);
    if rc == 0 {
        *flag = want;
    }
    rc
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{MockDelay, MockI2c};
    use std::{vec, vec::Vec};
    fn reply(r: u8, v: u8) -> HwResult<Vec<u8>> {
        Ok(vec![v, crc8_msb(&[0xc9, r, v])])
    }
    #[test]
    fn handoff() {
        let mut b = MockI2c::default();
        let mut d = MockDelay::default();
        b.replies.extend([
            reply(23, 1),
            reply(27, 0x40),
            Ok(vec![]),
            Ok(vec![]),
            reply(27, 208),
            reply(23, 0x45),
        ]);
        prepare(&mut b, &mut d).unwrap();
        assert_eq!(d.elapsed_us, 3000);
        assert_eq!(b.log[2].1[..2], [27, 208]);
        assert_eq!(b.log[3].1[..2], [23, 65]);
    }
    #[test]
    fn crc_and_voltage_guard() {
        let mut b = MockI2c::default();
        let mut d = MockDelay::default();
        b.replies
            .extend([Ok(vec![0, 0]), reply(23, 1), reply(27, 2)]);
        assert_eq!(prepare(&mut b, &mut d), Err(HwError::Errno(-74)));
        assert_eq!(prepare(&mut b, &mut d), Err(HwError::Range));
        assert_eq!(d.elapsed_us, 0);
    }
    #[test]
    fn irq_exit_and_wake() {
        let mut g = Gates::default();
        let mut log = Vec::new();
        g.suspend(true, |_| panic!());
        g.irq(true, |x| log.push(x));
        g.suspend(true, |on| {
            assert!(on);
            0
        });
        g.suspend(false, |on| {
            assert!(!on);
            0
        });
        for on in [false, false, true, true] {
            g.irq(on, |x| log.push(x));
        }
        assert_eq!(log, [true, false, true]);
    }
    #[test]
    fn balanced_clock_and_failure() {
        let mut g = Gates::default();
        assert_eq!(g.clock(true, |_| -5), -5);
        let mut log = Vec::new();
        for on in [false, true, true, false, false] {
            g.clock(on, |x| {
                log.push(x);
                0
            });
        }
        assert_eq!(log, [true, false]);
    }
    #[test]
    fn reset_timing() {
        let mut d = MockDelay::default();
        let mut log = Vec::new();
        pulse(true, |x| log.push(x), &mut d);
        assert_eq!(log, [true, false]);
        assert_eq!(d.elapsed_us, 75000);
    }

    #[test]
    fn wake_failure_does_not_leak_a_reference() {
        let mut gates = Gates::default();
        gates.irq(true, |_| {});
        assert_eq!(gates.suspend(true, |_| -22), -22);
        gates.suspend(false, |_| panic!());
        gates.suspend(true, |enable| {
            assert!(enable);
            0
        });
        gates.suspend(true, |_| panic!());
        gates.suspend(false, |enable| {
            assert!(!enable);
            0
        });
    }
}
