// SPDX-License-Identifier: GPL-2.0-only
//! Synchronous operations supplied by a driver or a deterministic host mock.
#![forbid(unsafe_code)]

/// Portable hardware failures with Linux errno mappings.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum HwError {
    /// Transfer failed.
    Io,
    /// Deadline expired.
    Timeout,
    /// Malformed request.
    Invalid,
    /// Resource in use.
    Busy,
    /// Device absent.
    NoDev,
    /// Value outside the supported range.
    Range,
    /// Retry later.
    Again,
    /// Preserve a negative Linux error from an adapter.
    Errno(i32),
}

impl HwError {
    /// Return the negative errno used by Linux callbacks.
    pub const fn to_errno(&self) -> i32 {
        match *self {
            Self::Io => -5,
            Self::Timeout => -110,
            Self::Invalid => -22,
            Self::Busy => -16,
            Self::NoDev => -19,
            Self::Range => -34,
            Self::Again => -11,
            Self::Errno(code) => code,
        }
    }
}

/// A hardware operation that can fail.
pub type HwResult<T = ()> = core::result::Result<T, HwError>;

/// Vendor daemons write fixed-size C buffers, including padding past NUL.
pub fn sysfs_text(raw: &[u8]) -> &[u8] {
    raw.split(|&b| b == 0)
        .next()
        .unwrap_or_default()
        .trim_ascii()
}

/// Decimal sysfs input with Linux-style optional sign and whitespace.
pub fn integer(input: &[u8]) -> HwResult<i32> {
    if input.len() > 32 {
        return Err(HwError::Invalid);
    }
    let (negative, digits) = match input.trim_ascii() {
        [b'-', rest @ ..] => (true, rest),
        [b'+', rest @ ..] => (false, rest),
        digits => (false, digits),
    };
    if digits.is_empty() {
        return Err(HwError::Invalid);
    }
    digits.iter().try_fold(0i32, |value, &byte| {
        if !byte.is_ascii_digit() {
            return Err(HwError::Invalid);
        }
        let digit = i32::from(byte - b'0');
        value
            .checked_mul(10)
            .and_then(|v| v.checked_add(if negative { -digit } else { digit }))
            .ok_or(HwError::Invalid)
    })
}

/// Parse a complete, bounded decimal sysfs record without allocation.
pub fn sysfs_numbers<const N: usize>(input: &[u8]) -> HwResult<[i32; N]> {
    if input.len() > 128 {
        return Err(HwError::Invalid);
    }
    let mut fields = input
        .split(u8::is_ascii_whitespace)
        .filter(|s| !s.is_empty());
    let mut values = [0; N];
    for value in &mut values {
        let field = fields.next().ok_or(HwError::Invalid)?;
        *value = integer(field)?;
    }
    if fields.next().is_some() {
        return Err(HwError::Invalid);
    }
    Ok(values)
}

#[test]
fn batterysecret_fixed_buffers() {
    assert_eq!(sysfs_text(b"1\0\0\0"), b"1");
    assert_eq!(sysfs_text(b"0\0\0\0"), b"0");
    assert_eq!(sysfs_text(b" 1\n\0ignored"), b"1");
    assert_eq!(sysfs_numbers(sysfs_text(b"3 1\0\0")), Ok([3, 1]));
    for value in *b"01" {
        let mut raw = [0; 70];
        raw[0] = value;
        assert_eq!(sysfs_text(&raw), &[value]);
        assert_eq!(
            sysfs_numbers(sysfs_text(&raw)),
            Ok([i32::from(value - b'0')])
        );
    }
}

/// Time supplied by the caller, in microseconds.
pub trait Delay {
    /// Wait for at least `us` microseconds.
    fn delay_us(&mut self, us: u32);
}

/// Ordered word accesses, with byte offsets relative to the mapping.
pub trait Mmio {
    /// Read a register.
    fn read32(&mut self, off: usize) -> HwResult<u32>;
    /// Write a register.
    fn write32(&mut self, off: usize, val: u32) -> HwResult;
    /// Replace the selected bits and preserve the others.
    fn update32(&mut self, off: usize, mask: u32, val: u32) -> HwResult {
        let old = self.read32(off)?;
        self.write32(off, (old & !mask) | (val & mask))
    }
    /// Sample at most `tries` times, delaying only between samples.
    fn poll_until(
        &mut self,
        off: usize,
        mask: u32,
        want: u32,
        step_us: u32,
        tries: u32,
        delay: &mut impl Delay,
    ) -> HwResult<u32> {
        for left in (0..tries).rev() {
            let val = self.read32(off)?;
            if val & mask == want {
                return Ok(val);
            }
            if left != 0 {
                delay.delay_us(step_us);
            }
        }
        Err(HwError::Timeout)
    }
}

/// I²C bus with explicit slave addresses.
pub trait I2cBus {
    /// Write, then read with a repeated START. Empty buffers omit that phase.
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult;
    /// Issue a write-only transfer.
    fn write(&mut self, addr: u16, tx: &[u8]) -> HwResult {
        self.write_read(addr, tx, &mut [])
    }
}

/// SPI endpoint with chip select and mode configured by the driver.
pub trait SpiBus {
    /// Exchange equal-length buffers under one chip select.
    fn transfer(&mut self, tx: &[u8], rx: &mut [u8]) -> HwResult;
}

/// Register map with bus-specific addressing and locking.
pub trait Regmap {
    /// Read a register.
    fn read(&mut self, reg: u32) -> HwResult<u32>;
    /// Write a register.
    fn write(&mut self, reg: u32, val: u32) -> HwResult;
    /// Update masked bits under the map's lock.
    fn update_bits(&mut self, reg: u32, mask: u32, val: u32) -> HwResult;
}

/// Arm secure monitor interface.
pub trait Smc {
    /// Invoke function x0 with x1..x7, returning x0..x3.
    fn call(&mut self, function: u32, args: [u64; 7]) -> HwResult<[u64; 4]>;
}
