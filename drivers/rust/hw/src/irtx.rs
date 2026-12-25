// SPDX-License-Identifier: GPL-2.0-only
#![forbid(unsafe_code)]
//! PWM1 memory mode. HAL appends a duration in microseconds to the waveform.
use crate::hw_traits::{HwError, HwResult, Mmio};
const CLOCK_HZ: u64 = 26_000_000;
const PWM_ENABLE: usize = 0x0000;
const PWM_CON: usize = 0x0010;
const PWM_HDUR: usize = 0x0014;
const PWM_LDUR: usize = 0x0018;
const PWM_GDUR: usize = 0x001c;
const PWM_BUF0: usize = 0x0020;
const PWM_SIZE: usize = 0x0024;
const PWM_WAVES: usize = 0x0038;
const PWM_BUF0_HI: usize = 0x004c;
const PWM_INT_ENABLE: usize = 0x0200;
const PWM_INT_ACK: usize = 0x0208;
const PWM_CK_26M: usize = 0x0210;
const PWM_MEM_MODE: u32 = 0x7e20;
/// Set carrier frequency in Hz.
pub const IOC_FREQ: u32 = 0x4004_5200;
/// Query PWM support.
pub const IOC_SOLUTION: u32 = 0x8004_5201;
/// Set a percentage or packed duty ratio.
pub const IOC_DUTY: u32 = 0x4004_5202;
/// Control the LED pin.
pub const IOC_LED: u32 = 0x4004_520a;

/// Required PWM mapping size.
pub const WINDOW: usize = PWM_CK_26M + 4;
const LIMIT_US: u64 = 2_000_000;
/// Validate the write size before allocation and exclude the trailer.
pub fn words(count: usize) -> HwResult<usize> {
    if !(8..=4 * 4097).contains(&count) || count & 3 != 0 {
        return Err(HwError::Invalid);
    }
    Ok(count / 4 - 1)
}
/// Carrier settings for one open device.
pub struct Config {
    carrier: u32,
    cycle: u32,
    duty: u32,
}
impl Default for Config {
    fn default() -> Self {
        Self {
            carrier: 38009,
            cycle: 3,
            duty: 1,
        }
    }
}
impl Config {
    /// Apply a validated timing ioctl.
    pub fn configure(&mut self, cmd: u32, value: u32) -> HwResult {
        match cmd {
            IOC_FREQ if (10000..=100000).contains(&value) => self.carrier = value,
            IOC_DUTY => {
                let (d, c) = if value <= 0xffff {
                    (value, 100)
                } else {
                    (value >> 16, value & 0xffff)
                };
                if d == 0 || d >= c {
                    return Err(HwError::Invalid);
                }
                self.duty = d;
                self.cycle = c;
            }
            _ => return Err(HwError::Invalid),
        }
        Ok(())
    }
    /// Check both the hardware time and the HAL trailer.
    pub fn frame(&self, count: usize, duration: u32) -> HwResult<Frame> {
        let data = words(count)? as u32;
        let denom = u64::from(self.carrier) * u64::from(self.cycle);
        if denom == 0 {
            return Err(HwError::Invalid);
        }
        let ticks = ((CLOCK_HZ * u64::from(self.duty) + denom / 2) / denom).clamp(2, 65535);
        // A short trailer cannot authorize freeing a live DMA buffer.
        let wait_us = (u64::from(data) * 32 * ticks)
            .div_ceil(26)
            .max(u64::from(duration));
        if wait_us > LIMIT_US {
            return Err(HwError::Invalid);
        }
        Ok(Frame {
            data,
            ticks: ticks as u32,
            wait_us: wait_us as u32,
        })
    }
}
/// Validated single-wave transfer.
pub struct Frame {
    data: u32,
    ticks: u32,
    /// Minimum wait before shutdown in microseconds.
    pub wait_us: u32,
}
impl Frame {
    /// Program PWM1 with output disabled.
    pub fn prepare(&self, io: &mut impl Mmio, dma: u64) -> HwResult {
        io.update32(PWM_ENABLE, 1, 0)?;
        io.write32(PWM_CK_26M, 1)?;
        io.write32(PWM_INT_ACK, 1)?;
        io.update32(PWM_INT_ENABLE, 1, 1)?;
        for (reg, value) in [
            (PWM_CON, PWM_MEM_MODE),
            (PWM_HDUR, self.ticks - 1),
            (PWM_LDUR, self.ticks - 1),
            (PWM_GDUR, 0),
            (PWM_BUF0, dma as u32),
            (PWM_BUF0_HI, (dma >> 32) as u32 & 15),
            (PWM_SIZE, self.data - 1),
            (PWM_WAVES, 1),
        ] {
            io.write32(reg, value)?;
        }
        Ok(())
    }
    /// Enable PWM1 after the DMA barrier.
    pub fn start(&self, io: &mut impl Mmio) -> HwResult {
        io.update32(PWM_ENABLE, 1, 1)
    }
    /// Stop output and acknowledge the channel.
    pub fn stop(&self, io: &mut impl Mmio) -> HwResult {
        io.update32(PWM_ENABLE, 1, 0)?;
        io.update32(PWM_INT_ENABLE, 1, 0)?;
        io.write32(PWM_INT_ACK, 1)
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::MockMmio;
    #[test]
    fn allocation_bound() {
        for n in [0, 4, 9, 4098 * 4, usize::MAX] {
            assert!(words(n).is_err())
        }
        assert_eq!(words(4097 * 4), Ok(4096));
    }
    #[test]
    fn duration_checks_both_sources() {
        let mut c = Config::default();
        assert!(c.frame(8, u32::MAX).is_err());
        assert_eq!(c.frame(8, 2000000).unwrap().wait_us, 2000000);
        assert_eq!(c.frame(8, 1).unwrap().wait_us, 281);
        c.configure(IOC_FREQ, 10000).unwrap();
        assert!(c.frame(4097 * 4, 1).is_err());
    }
    #[test]
    fn duty_and_frequency() {
        let mut c = Config::default();
        for n in [0, 100, 0x10000, 0x30003] {
            assert!(c.configure(IOC_DUTY, n).is_err())
        }
        assert!(c.configure(IOC_FREQ, u32::MAX).is_err());
        c.configure(IOC_DUTY, 50).unwrap();
        assert_eq!(c.frame(8, 0).unwrap().ticks, 342);
        c.configure(IOC_DUTY, 0x10003).unwrap();
        assert_eq!(c.frame(8, 0).unwrap().ticks, 228);
    }
    #[test]
    fn pwm_sequence() {
        let f = Config::default().frame(12, 0).unwrap();
        let mut io = MockMmio::default();
        io.regs.insert(PWM_ENABLE, 6);
        io.regs.insert(PWM_INT_ENABLE, 4);
        f.prepare(&mut io, 0x3_12345678).unwrap();
        assert_eq!(io.regs[&PWM_SIZE], 1);
        assert_eq!(io.regs[&PWM_BUF0_HI], 3);
        assert_eq!(io.regs[&PWM_HDUR], 227);
        f.start(&mut io).unwrap();
        assert_eq!(io.regs[&PWM_ENABLE], 7);
        f.stop(&mut io).unwrap();
        assert_eq!(io.regs[&PWM_ENABLE], 6);
        assert_eq!(io.regs[&PWM_INT_ENABLE], 4);
    }
}
