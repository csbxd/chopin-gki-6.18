// SPDX-License-Identifier: GPL-2.0-only
#![forbid(unsafe_code)]
//! ST54H spidev UAPI. Descriptors are four little-endian words on both ABIs.
use crate::hw_traits::{Delay, HwError, HwResult};
/// Maximum payload per direction.
pub const BUFSIZE: usize = 4096;
/// Descriptor storage limit.
pub const MAX_XFERS: usize = 512;
/// User-visible mode bits.
pub const SPI_MODE_MASK: u32 = 0x0000_0fff;
/// LSB-first flag.
pub const SPI_LSB_FIRST: u32 = 0x08;
/// Read byte mode.
pub const SPI_IOC_RD_MODE: u32 = 0x8001_6b01;
/// Set byte mode.
pub const SPI_IOC_WR_MODE: u32 = 0x4001_6b01;
/// Read bit order.
pub const SPI_IOC_RD_LSB_FIRST: u32 = 0x8001_6b02;
/// Set bit order.
pub const SPI_IOC_WR_LSB_FIRST: u32 = 0x4001_6b02;
/// Read word width.
pub const SPI_IOC_RD_BITS_PER_WORD: u32 = 0x8001_6b03;
/// Set word width.
pub const SPI_IOC_WR_BITS_PER_WORD: u32 = 0x4001_6b03;
/// Read bus frequency.
pub const SPI_IOC_RD_MAX_SPEED_HZ: u32 = 0x8004_6b04;
/// Set bus frequency.
pub const SPI_IOC_WR_MAX_SPEED_HZ: u32 = 0x4004_6b04;
/// Read extended mode.
pub const SPI_IOC_RD_MODE32: u32 = 0x8004_6b05;
/// Set extended mode.
pub const SPI_IOC_WR_MODE32: u32 = 0x4004_6b05;
/// Query power latch.
pub const ST54SPI_IOC_RD_POWER: u32 = 0x8004_6b63;
/// Set power and reset.
pub const ST54SPI_IOC_WR_POWER: u32 = 0x4004_6b63;

/// Device settings published only after spi_setup accepts the change.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Settings {
    /// Includes the controller-specific mode bits userspace cannot change.
    pub mode: u32,
    /// Default bits per word.
    pub bits: u8,
    /// Transport speed, bounded by the physical device.
    pub speed: u32,
}

impl Settings {
    /// Apply a single SET command. The adapter rolls back device fields on failure.
    pub fn configure(
        &mut self,
        cmd: u32,
        value: u32,
        maximum: u32,
        setup: impl FnOnce(Self) -> i32,
    ) -> i32 {
        let mut next = *self;
        match cmd {
            SPI_IOC_WR_MODE | SPI_IOC_WR_MODE32 if value & !SPI_MODE_MASK == 0 => {
                next.mode = (self.mode & !SPI_MODE_MASK) | value;
            }
            SPI_IOC_WR_LSB_FIRST => {
                if value != 0 {
                    next.mode |= SPI_LSB_FIRST;
                } else {
                    next.mode &= !SPI_LSB_FIRST;
                }
            }
            SPI_IOC_WR_BITS_PER_WORD => next.bits = if value == 0 { 8 } else { value as u8 },
            SPI_IOC_WR_MAX_SPEED_HZ => {
                next.speed = if maximum != 0 && (value == 0 || value > maximum) {
                    maximum
                } else {
                    value
                }
            }
            _ => return HwError::Invalid.to_errno(),
        }
        let rc = setup(next);
        if rc == 0 {
            *self = next;
        }
        rc
    }
}

/// Validate SPI_IOC_MESSAGE direction, magic and descriptor size.
pub fn message_count(cmd: u32) -> HwResult<usize> {
    if cmd & 0xc000_ffff != 0x4000_6b00 {
        return Err(HwError::Errno(-25));
    }
    let size = (cmd >> 16) & 0x3fff;
    if size & 31 != 0 {
        return Err(HwError::Invalid);
    }
    Ok(size as usize / 32)
}
/// Convert a Linux completion status to the userspace byte count.
pub fn completed(status: i32, count: usize) -> isize {
    if status < 0 {
        status as isize
    } else {
        count as isize
    }
}
/// Requests serialized with all SPI transfers.
#[derive(Clone, Copy)]
pub enum Request {
    /// First open starts communication.
    Open,
    /// Last close releases implicit power.
    Close,
    /// Explicit HAL power level, retained across close if asserted.
    Hold(bool),
    /// Ignore remaining handles and the HAL latch.
    Remove,
}

/// ST54H power ownership. Keep the open count separate from explicit power.
#[derive(Default)]
pub struct Power {
    users: u32,
    hold: bool,
    on: bool,
    comm: bool,
}

impl Power {
    /// True only after the GPIO and pinctrl sequence completed.
    pub fn powered(&self) -> bool {
        self.on
    }

    /// The HAL can hold power after close. Only an open session owns SPI5.
    pub fn communicating(&self) -> bool {
        self.comm
    }

    /// An explicit power-off may stop the caller's session but cannot
    /// interrupt another open file. Failed opens acquire no reference.
    pub fn apply(
        &mut self,
        request: Request,
        mut pins: impl FnMut(bool) -> i32,
        mut reset: impl FnMut(bool) -> i32,
        mut clock: impl FnMut(bool) -> i32,
        d: &mut impl Delay,
    ) -> i32 {
        let (users, hold, on) = match request {
            Request::Open => {
                let Some(n) = self.users.checked_add(1) else {
                    return -75;
                };
                (n, self.hold, true)
            }
            Request::Close => {
                let Some(n) = self.users.checked_sub(1) else {
                    return HwError::Invalid.to_errno();
                };
                (n, self.hold, self.hold || (n != 0 && self.on))
            }
            Request::Hold(hold) => (self.users, hold, hold || self.users > 1),
            Request::Remove => (0, false, false),
        };
        if on && !self.on {
            let rc = reset(true);
            if rc < 0 {
                return rc;
            }
            d.delay_us(1000);
            let rc = pins(true);
            if rc < 0 {
                reset(false);
                pins(false);
                return rc;
            }
            d.delay_us(4000);
        }
        let comm = on && users != 0;
        if comm != self.comm {
            let rc = clock(comm);
            if rc < 0 {
                if on && !self.on {
                    reset(false);
                    pins(false);
                }
                return rc;
            }
            self.comm = comm;
        }
        self.on |= on;
        self.users = users;
        self.hold = hold;
        if !on && (self.on || matches!(request, Request::Remove)) {
            d.delay_us(2000);
            let rc = reset(false);
            if rc < 0 {
                return rc;
            }
            self.on = false;
            return pins(false);
        }
        0
    }
}
#[derive(Default)]
/// Independent TX and RX positions within the bounce buffers.
pub struct Message {
    tx: usize,
    rx: usize,
    total: usize,
}
/// Decoded descriptor with bounded offsets and resolved defaults.
pub struct Transfer {
    /// Userspace source address.
    pub tx: u64,
    /// Userspace destination address.
    pub rx: u64,
    /// TX byte offset.
    pub tx_offset: usize,
    /// RX byte offset.
    pub rx_offset: usize,
    /// Transfer size in bytes.
    pub len: usize,
    /// Bus clock in Hz.
    pub speed: u32,
    /// Bits per word.
    pub bits: u8,
    /// Linux cs_change and lane bitfields.
    pub flags: u16,
    /// Transfer delay in microseconds.
    pub delay: u16,
    /// Inter-word delay in microseconds.
    pub word_delay: u16,
}
impl Message {
    /// Total bytes clocked over the wire.
    pub fn total(&self) -> usize {
        self.total
    }
    /// Validate and reserve both directions before changing either cursor.
    pub fn append(
        &mut self,
        [tx, rx, params, timing]: [u64; 4],
        speed: u32,
        bits: u8,
    ) -> HwResult<Transfer> {
        let len = params as u32 as usize;
        let hz = (params >> 32) as u32;
        let bpw = (timing >> 16) as u8;
        let ntx = if tx != 0 { len } else { 0 };
        let nrx = if rx != 0 { len } else { 0 };
        if len > BUFSIZE
            || ntx > BUFSIZE.saturating_sub(self.tx)
            || nrx > BUFSIZE.saturating_sub(self.rx)
            || len > (i32::MAX as usize).saturating_sub(self.total)
        {
            return Err(HwError::Errno(-90));
        }
        let x = Transfer {
            tx,
            rx,
            tx_offset: self.tx,
            rx_offset: self.rx,
            len,
            speed: if hz == 0 { speed } else { hz },
            bits: if bpw == 0 { bits } else { bpw },
            flags: (u16::from((timing >> 24) as u8 != 0) << 2)
                | (((timing >> 32) as u16 & 15) << 3)
                | (((timing >> 40) as u16 & 15) << 7),
            delay: timing as u16,
            word_delay: u16::from((timing >> 48) as u8),
        };
        self.tx = self.tx.saturating_add(ntx);
        self.rx = self.rx.saturating_add(nrx);
        self.total = self.total.saturating_add(len);
        Ok(x)
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::MockDelay;
    use std::vec::Vec;
    #[test]
    fn sync_status_is_not_a_length() {
        assert_eq!(completed(0, 4096), 4096);
        assert_eq!(completed(-110, 32), -110);
        assert_eq!(completed(-22, 0), -22);
    }
    #[test]
    fn validate_size_and_magic() {
        assert_eq!(message_count(0x40206b00), Ok(1));
        assert_eq!(message_count(0x7fe06b00), Ok(511));
        assert!(message_count(0x40016b00).is_err());
        assert!(message_count(0x80206b00).is_err());
    }
    #[test]
    fn full_duplex_and_split_buffers() {
        let mut p = Message::default();
        let a = p.append([1, 2, 4, 0], 5000000, 8).unwrap();
        assert_eq!((a.speed, a.bits, a.flags), (5000000, 8, 0));
        p.append([3, 0, 4092, 0], 1, 8).unwrap();
        let x = p.append([0, 4, 4092, 0], 1, 8).unwrap();
        assert_eq!((x.tx_offset, x.rx_offset, p.total()), (4096, 4, 8188));
        assert!(p.append([1, 0, 1, 0], 1, 8).is_err());
        assert!(Message::default()
            .append([0, 0, u64::MAX, 0], 1, 8)
            .is_err());
    }
    #[test]
    fn decode_delays_and_lane_flags() {
        let mut p = Message::default();
        let x = p
            .append([1, 2, 100 << 32 | 2, 0x0003_0402_0110_0005], 1, 8)
            .unwrap();
        assert_eq!(
            (x.len, x.speed, x.bits, x.flags, x.delay, x.word_delay),
            (2, 100, 16, 532, 5, 3)
        );
    }
    #[test]
    fn power_cycle() {
        use Request::*;
        let mut power = Power::default();
        let mut d = MockDelay::default();
        let mut pins = Vec::new();
        let mut reset = Vec::new();
        for (request, expected) in [
            (Open, true),
            (Open, true),
            (Hold(false), true),
            (Close, true),
            (Hold(true), true),
            (Close, true),
            (Open, true),
            (Hold(false), false),
            (Hold(true), true),
            (Remove, false),
        ] {
            assert_eq!(
                power.apply(
                    request,
                    |v| {
                        pins.push(v);
                        0
                    },
                    |v| {
                        reset.push(v);
                        0
                    },
                    |_| 0,
                    &mut d
                ),
                0
            );
            assert_eq!(power.powered(), expected);
        }
        assert_eq!(pins, [true, false, true, false]);
        assert_eq!(reset, pins);
        assert_eq!(d.elapsed_us, 14000);
    }

    #[test]
    fn spi_clock_tracks_communication_separately_from_power() {
        use Request::*;
        let mut p = Power::default();
        let mut d = MockDelay::default();
        let mut votes = Vec::new();
        for (req, powered, comm) in [
            (Open, true, true),
            (Open, true, true),
            (Close, true, true),
            (Hold(true), true, true),
            (Close, true, false),
            (Open, true, true),
            (Hold(false), false, false),
            (Hold(true), true, true),
            (Remove, false, false),
        ] {
            assert_eq!(
                p.apply(
                    req,
                    |_| 0,
                    |_| 0,
                    |on| {
                        votes.push(on);
                        0
                    },
                    &mut d
                ),
                0
            );
            assert_eq!((p.powered(), p.communicating()), (powered, comm));
        }
        assert_eq!(votes, [true, false, true, false, true, false]);
        let mut reset = Vec::new();
        assert_eq!(
            p.apply(
                Open,
                |_| 0,
                |on| {
                    reset.push(on);
                    0
                },
                |_| -5,
                &mut d
            ),
            -5
        );
        assert_eq!((p.users, p.powered(), p.communicating()), (0, false, false));
        assert_eq!(reset, [true, false]);
    }

    #[test]
    fn failed_open_rolls_back_power_and_reference() {
        let mut p = Power::default();
        let mut reset = Vec::new();
        assert_eq!(
            p.apply(
                Request::Open,
                |_| -110,
                |v| {
                    reset.push(v);
                    0
                },
                |_| 0,
                &mut MockDelay::default()
            ),
            -110
        );
        assert_eq!(reset, [true, false]);
        assert!(!p.powered());
        assert_eq!(p.users, 0);
        assert_eq!(
            p.apply(
                Request::Open,
                |_| 0,
                |_| -5,
                |_| 0,
                &mut MockDelay::default()
            ),
            -5
        );
        assert_eq!(p.users, 0);
    }

    #[test]
    fn setup_preserves_mode_and_rolls_back_on_error() {
        let mut settings = Settings {
            mode: 0x8000_0003,
            bits: 8,
            speed: 100,
        };
        let old = settings;
        assert_eq!(
            settings.configure(SPI_IOC_WR_MODE, 1, 500, |next| {
                assert_eq!(next.mode, 0x8000_0001);
                -110
            }),
            -110
        );
        assert_eq!(settings, old);
        assert_eq!(
            settings.configure(SPI_IOC_WR_MODE32, 0x10000, 500, |_| panic!()),
            -22
        );
        settings.configure(SPI_IOC_WR_LSB_FIRST, 1, 500, |_| 0);
        assert_eq!(settings.mode, old.mode | SPI_LSB_FIRST);
        settings.configure(SPI_IOC_WR_MAX_SPEED_HZ, 600, 500, |_| 0);
        assert_eq!(settings.speed, 500);
    }
}
