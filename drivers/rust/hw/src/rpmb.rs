// SPDX-License-Identifier: GPL-2.0-only
//! UFS RPMB framing shared by MiTEE and the native data interface.
#![forbid(unsafe_code)]

/// One-time key programming request.
pub const PROGRAM_KEY: u16 = 1;
/// Read the authenticated write counter.
pub const COUNTER: u16 = 2;
/// Authenticated block write.
pub const WRITE: u16 = 3;
/// Authenticated block read.
pub const READ: u16 = 4;
/// Wire frame size in bytes.
pub const FRAME: usize = 512;

// All multibyte fields on the wire are big-endian.
#[repr(C)]
/// JEDEC wire image, with multibyte integers stored big-endian.
pub struct Frame {
    /// Reserved padding.
    pub stuff: [u8; 196],
    /// Key or message authentication code.
    pub mac: [u8; 32],
    /// Block contents.
    pub data: [u8; 256],
    /// Read challenge echoed by the device.
    pub nonce: [u8; 16],
    /// Authenticated write counter.
    pub counter: u32,
    /// Starting block number.
    pub address: u16,
    /// Block count.
    pub count: u16,
    /// Device status.
    pub result: u16,
    /// Request or response type.
    pub request: u16,
}
const _: () = {
    assert!(core::mem::size_of::<Frame>() == FRAME);
    assert!(core::mem::offset_of!(Frame, data) == 228);
    assert!(core::mem::offset_of!(Frame, count) == 506);
    assert!(core::mem::offset_of!(Frame, request) == 510);
};
impl Frame {
    // All fields are integers or byte arrays.
    /// Zero-initialized wire frame.
    pub const EMPTY: Self = Self {
        stuff: [0; 196],
        mac: [0; 32],
        data: [0; 256],
        nonce: [0; 16],
        counter: 0,
        address: 0,
        count: 0,
        result: 0,
        request: 0,
    };
}

/// Follow-up request after writing data or programming a key.
pub const RESULT_READ: Frame = Frame {
    request: 5u16.to_be(),
    ..Frame::EMPTY
};
/// Byte length of the native SOTER size prefix.
pub const PREFIX: usize = core::mem::size_of::<u32>();
const INVALID: i32 = -22;
const SECURITY_PROTOCOL_IN: u8 = 0xa2;
const SECURITY_PROTOCOL_OUT: u8 = 0xb5;

#[derive(Debug, PartialEq, Eq)]
/// Native MTK RPMB operations.
pub enum Ioctl {
    /// Compatibility no-op for ioctl 1.
    Noop,
    /// Legacy transfer; true for writes.
    Legacy(bool),
    /// SOTER payload and the required request type.
    Soter(u16),
    /// Read the host reliable-write limit.
    Limit,
}

/// Decode a vendor ioctl number.
pub fn ioctl(cmd: u32) -> Result<Ioctl, i32> {
    Ok(match cmd {
        1 => Ioctl::Noop,
        3 | 4 => Ioctl::Legacy(cmd == 3),
        5 => Ioctl::Soter(WRITE),
        6 => Ioctl::Soter(READ),
        7 => Ioctl::Soter(COUNTER),
        8 => Ioctl::Limit,
        9 => Ioctl::Soter(PROGRAM_KEY),
        _ => return Err(-25), // ENOTTY
    })
}

/// The SOTER buffer contains a native length followed by whole wire frames.
pub fn payload_size(size: u32) -> Result<usize, i32> {
    let n = size as usize;
    if !(FRAME..=24 * 1024 - PREFIX).contains(&n) || !n.is_multiple_of(FRAME) {
        return Err(INVALID);
    }
    Ok(n)
}

/// MiTEE may reserve more frames than the first frame's count. A zero
/// geometry limit indicates no additional host restriction.
pub fn prepare(frames: &mut [Frame], kind: u16, limit: u32) -> Result<(), i32> {
    let n = u16::try_from(frames.len()).map_err(|_| INVALID)?;
    let first = frames.first_mut().ok_or(INVALID)?;
    if u16::from_be(first.request) != kind {
        return Err(INVALID);
    }
    match kind {
        READ => first.count = n.to_be(),
        WRITE => {
            let count = u16::from_be(first.count);
            if count > n || (limit != 0 && u32::from(count) > limit) {
                return Err(INVALID);
            }
        }
        COUNTER | PROGRAM_KEY => (),
        _ => return Err(INVALID),
    }
    Ok(())
}

/// Lengths and intermediate result phase for one transaction.
pub struct Exchange {
    /// Bytes to send.
    pub tx: usize,
    /// Whether a result request is required before reading.
    pub result: bool,
    /// Bytes to receive.
    pub rx: usize,
}

/// Plan a sequence without overwriting unused response frames.
pub fn plan(frames: &[Frame]) -> Result<Exchange, i32> {
    let kind = u16::from_be(frames.first().ok_or(INVALID)?.request);
    if !matches!(kind, PROGRAM_KEY | COUNTER | WRITE | READ) {
        return Err(INVALID);
    }
    let size = core::mem::size_of_val(frames);
    Ok(Exchange {
        tx: if kind == WRITE { size } else { FRAME },
        result: matches!(kind, WRITE | PROGRAM_KEY),
        rx: if kind == READ { size } else { FRAME },
    })
}

/// Build a SECURITY PROTOCOL command with a big-endian byte length.
pub fn cdb(out: bool, bytes: usize) -> Result<[u8; 12], i32> {
    if bytes == 0 || !bytes.is_multiple_of(FRAME) {
        return Err(INVALID);
    }
    let [a, b, c, d] = u32::try_from(bytes).map_err(|_| INVALID)?.to_be_bytes();
    let opcode = if out {
        SECURITY_PROTOCOL_OUT
    } else {
        SECURITY_PROTOCOL_IN
    };
    Ok([opcode, 0xec, 0, 1, 0, 0, a, b, c, d, 0, 0])
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn scsi_byte_lengths() {
        for (out, opcode) in [(false, 0xa2), (true, 0xb5)] {
            assert_eq!(
                cdb(out, 0x12345600),
                Ok([opcode, 0xec, 0, 1, 0, 0, 0x12, 0x34, 0x56, 0, 0, 0])
            );
            for n in [0, 511, 513, usize::MAX] {
                assert_eq!(cdb(out, n), Err(INVALID));
            }
        }
    }

    #[test]
    fn ioctl_numbers_and_framing() {
        use Ioctl::*;
        for (cmd, op) in [
            (1, Noop),
            (3, Legacy(true)),
            (4, Legacy(false)),
            (5, Soter(3)),
            (6, Soter(4)),
            (7, Soter(2)),
            (8, Limit),
            (9, Soter(1)),
        ] {
            assert_eq!(ioctl(cmd), Ok(op));
        }
        for cmd in [0, 2, 10, u32::MAX] {
            assert_eq!(ioctl(cmd), Err(-25));
        }
        for n in 0..=24576 {
            assert_eq!(payload_size(n).is_ok(), n > 0 && n < 24576 && n % 512 == 0);
        }
    }

    #[test]
    fn tx_result_rx_phases_and_request_validation() {
        assert!(plan(&[]).is_err());
        assert_eq!(RESULT_READ.request.to_ne_bytes(), [0, 5]);
        let mut frames = [Frame::EMPTY, Frame::EMPTY];
        for kind in 0u16..=5 {
            frames[0].request = kind.to_be();
            for requested in 1..=4 {
                assert_eq!(
                    prepare(&mut frames, requested, 0).is_ok(),
                    requested == kind
                );
            }
            if !(1..=4).contains(&kind) {
                assert!(plan(&frames).is_err());
                continue;
            }
            let op = plan(&frames).unwrap();
            assert_eq!(op.tx, if kind == 3 { 1024 } else { 512 });
            assert_eq!(op.rx, if kind == 4 { 1024 } else { 512 });
            assert_eq!(op.result, kind == 1 || kind == 3);
        }
        assert_eq!(frames[0].count.to_ne_bytes(), [0, 2]);
    }

    #[test]
    fn padded_writes_respect_capacity_and_reliable_limit() {
        let mut frames = [Frame::EMPTY, Frame::EMPTY];
        frames[0].request = WRITE.to_be();
        for n in 0u16..=3 {
            frames[0].count = n.to_be();
            for limit in 0..=3 {
                assert_eq!(
                    prepare(&mut frames, WRITE, limit).is_ok(),
                    n <= 2 && (limit == 0 || u32::from(n) <= limit)
                );
            }
        }
    }
}
