// SPDX-License-Identifier: GPL-2.0-only
//! Novatek NT36672C FW02 protocol, display transitions and Type B contacts.
#![forbid(unsafe_code)]

use crate::hw_traits::{Delay, HwError, HwResult, SpiBus};

/// Maximum size of the pinned FW02 image.
pub const FW_SIZE: usize = 139_264;
/// Digest of the verified panel-specific runtime image, checked on cache fill.
pub const FW_DIGEST: [u8; 32] = [
    0x11, 0x04, 0x54, 0xa1, 0xba, 0xdf, 0xb7, 0xac, 0x2e, 0x43, 0x45, 0x94, 0x46, 0x5f, 0xdb, 0xc8,
    0x03, 0x42, 0x20, 0x0e, 0x59, 0x58, 0x0a, 0xab, 0xf2, 0xfb, 0x4f, 0xaa, 0xcf, 0x2b, 0xfd, 0xff,
];
/// Number of Type B contact slots.
pub const SLOTS: usize = 10;
/// Bytes including checksum, excluding SPI command and dummy byte.
pub const BYTES: usize = 65;
const EVENT: u32 = 0x22d00;
const CMD: u32 = EVENT + 0x50;
const BAD_IMAGE: HwError = HwError::Errno(-74);
const REGIONS: [(u32, u32, u32); 5] = [
    (0x100, 0, 0x124ec),
    (0x180d0, 0x27110, 0x44f8),
    (0, 0x27010, 0x100),
    (0x125ec, 0x124ec, 0xade),
    (0x130ca, 0x20000, 0x8e6),
];

/// One decoded finger. Zero pressure denotes an unused slot.
#[derive(Default, Clone, Copy, Debug, Eq, PartialEq)]
pub struct Slot {
    /// Horizontal pixel.
    pub x: u16,
    /// Vertical pixel.
    pub y: u16,
    /// Contact pressure, capped at 1000.
    pub pressure: u16,
    /// Contact major axis.
    pub width: u8,
}

/// A complete report, indexed by finger ID minus one.
pub type Slots = [Slot; SLOTS];

fn checksum(p: &[u8; BYTES]) -> bool {
    p.iter().fold(0u8, |a, b| a.wrapping_add(*b)) == 0
}

/// Native and extended gesture reports use different ID locations.
pub fn double_click(p: &[u8; BYTES]) -> bool {
    checksum(p) && (p[0] >> 3 == 15 || (p[0] >> 3 == 30 && p[1] == 1 && p[2] == 15))
}

/// Decode atomically so a corrupt report cannot drop valid contacts.
pub fn decode(p: &[u8; BYTES]) -> Option<Slots> {
    if !checksum(p) || (p[0] != 0xff && p[0] >> 3 > SLOTS as u8) {
        return None;
    }
    let mut slots = Slots::default();
    for (i, d) in p.as_chunks::<6>().0.iter().take(SLOTS).enumerate() {
        let id = d[0] >> 3;
        if id == 0 || id > SLOTS as u8 || !matches!(d[0] & 7, 1 | 2) {
            continue;
        }
        let slot = slots.get_mut(usize::from(id - 1))?;
        let x = u16::from(d[1]) * 16 + u16::from(d[3] >> 4);
        let y = u16::from(d[2]) * 16 + u16::from(d[3] & 15);
        if slot.pressure != 0 || x >= 1080 || y >= 2400 {
            return None;
        }
        let upper = match i {
            0 => p[62],
            1 => p[63],
            _ => 0,
        };
        *slot = Slot {
            x,
            y,
            pressure: u16::from_le_bytes([d[5], upper]).clamp(1, 1000),
            width: d[4].max(1),
        };
    }
    Some(slots)
}

/// Work required by a serialized panel notification.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Transition {
    /// Already in the requested state, or SPI resume is pending.
    Idle,
    /// Release all slots before putting the controller to sleep.
    Blank,
    /// Reload the controller on the wake workqueue.
    Reload,
}

/// Controller mode, independent of the parent SPI master's PM state.
#[repr(u8)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum PanelMode {
    /// Normal touch reports. Zero for the shell's zeroed probe allocation.
    #[default]
    Active,
    /// Gesture reports with IRQ wake armed.
    GestureWake,
    /// No reports until firmware has been reloaded.
    DeepSleep,
}

/// Display policy, independent of system sleep. Failed reloads remain retryable.
#[derive(Default)]
pub struct Display {
    /// Last valid frame.
    pub slots: Slots,
    /// Current controller mode.
    pub mode: PanelMode,
    /// The parent SPI master may be asleep.
    pub pm_suspended: bool,
    /// An IRQ arrived before the master resumed.
    pub pending_irq: bool,
    /// Latest desired panel state.
    pub on: bool,
}
impl Display {
    /// Apply the latest display request while holding the I/O lock.
    pub fn display(&mut self, on: bool) -> Transition {
        self.on = on;
        if !on && self.mode == PanelMode::Active {
            self.slots = Slots::default();
            self.mode = PanelMode::DeepSleep;
            Transition::Blank
        } else if self.needs_reload() {
            Transition::Reload
        } else {
            Transition::Idle
        }
    }

    /// Recheck at execution time in case system sleep overtook the worker.
    pub fn needs_reload(&self) -> bool {
        self.on && self.mode != PanelMode::Active && !self.pm_suspended
    }

    /// Exit gesture mode even when firmware reload fails.
    pub fn resumed(&mut self, success: bool) {
        self.mode = if success {
            PanelMode::Active
        } else {
            PanelMode::DeepSleep
        };
    }
    /// Preserve an edge while SPI is unavailable.
    pub fn accept_irq(&mut self) -> bool {
        if self.pm_suspended {
            self.pending_irq = true;
            return false;
        }
        self.mode != PanelMode::DeepSleep
    }
}

/// Translate Xiaomi touch feature values into FW02 host commands.
pub fn command(mode: usize, val: i32) -> Option<[u8; 2]> {
    Some(match mode {
        2 => [0x71, val.clamp(0, 2) as u8],
        3 => [0x70, val.clamp(0, 2) as u8],
        7 => [0x72, val.clamp(0, 3) as u8],
        8 => [
            match val {
                1 => 0xbc,
                3 => 0xbb,
                _ => 0xba,
            },
            0,
        ],
        11 => [if val == 0 { 0x76 } else { 0x75 }, 0],
        _ => return None,
    })
}

/// Only the supported NT36672C trims share this SRAM layout.
pub fn supported(id: [u8; 6]) -> bool {
    matches!(id, [0x0c..=0x0e | 0x20, _, _, 0x72, 0x66, 3])
}

fn region(data: &[u8], offset: usize, len: usize) -> HwResult<&[u8]> {
    data.get(offset..offset.checked_add(len).ok_or(BAD_IMAGE)?)
        .ok_or(BAD_IMAGE)
}

/// HW CRC v2 calculates the CRC. Only ILM is immutable after reset.
pub fn verify_ilm(fw: &[u8], actual: [u8; 4]) -> HwResult {
    if region(fw, 24, 4)? == actual {
        Ok(())
    } else {
        Err(BAD_IMAGE)
    }
}

/// XDATA page cache for a single serialized SPI endpoint.
pub struct Controller {
    page: u32,
}
impl Default for Controller {
    fn default() -> Self {
        Self { page: u32::MAX }
    }
}

impl Controller {
    fn select(&mut self, bus: &mut impl SpiBus, addr: u32) -> HwResult {
        let page = addr >> 7;
        if page != self.page {
            self.page = u32::MAX;
            bus.transfer(&[0xff, (addr >> 15) as u8, page as u8], &mut [0; 3])?;
            self.page = page;
        }
        Ok(())
    }

    fn write(&mut self, bus: &mut impl SpiBus, addr: u32, data: &[u8]) -> HwResult {
        if data.is_empty() || data.len() > 128 {
            return Err(HwError::Invalid);
        }
        self.select(bus, addr)?;
        let mut tx = [0u8; 129];
        let n = data.len() + 1;
        tx[0] = 0x80 | (addr as u8 & 127);
        tx[1..n].copy_from_slice(data);
        let result = bus.transfer(&tx[..n], &mut [0; 129][..n]);
        if result.is_err() || (addr == 0x3f0fe && data == [0x69]) {
            self.page = u32::MAX
        }
        result
    }

    fn read(&mut self, bus: &mut impl SpiBus, addr: u32, out: &mut [u8]) -> HwResult {
        if out.is_empty() || out.len() > BYTES {
            return Err(HwError::Invalid);
        }
        self.select(bus, addr)?;
        let mut tx = [0; BYTES + 2];
        let mut rx = [0; BYTES + 2];
        let n = out.len() + 2;
        tx[0] = addr as u8 & 127;
        bus.transfer(&tx[..n], &mut rx[..n])?;
        out.copy_from_slice(&rx[2..n]);
        Ok(())
    }

    fn reset(&mut self, bus: &mut (impl SpiBus + Delay)) -> HwResult {
        self.write(bus, 0x3f0fe, &[0x69])?;
        bus.delay_us(6000);
        self.write(bus, 0x3f310, &[0])
    }

    /// Check trim before exposing input to userspace.
    pub fn identify(&mut self, bus: &mut (impl SpiBus + Delay)) -> HwResult {
        self.write(bus, 0x7fff80, &[0x5a])?;
        bus.delay_us(12000);
        let mut id = [0; 6];
        for attempt in 0..3 {
            if attempt != 0 {
                bus.delay_us(30000)
            }
            self.reset(bus)?;
            self.read(bus, 0x3f004, &mut id)?;
            if supported(id) {
                return Ok(());
            }
        }
        Err(HwError::NoDev)
    }

    /// Read a full packet under one chip select.
    pub fn packet(&mut self, bus: &mut impl SpiBus) -> HwResult<[u8; BYTES]> {
        let mut p = [0; BYTES];
        self.read(bus, EVENT, &mut p)?;
        Ok(p)
    }

    /// Arm LPWG or enter deep sleep.
    pub fn sleep(&mut self, bus: &mut impl SpiBus, gesture: bool) -> HwResult {
        self.page = u32::MAX;
        self.write(bus, CMD, &[if gesture { 0x13 } else { 0x11 }])
    }

    /// Set a supported Xiaomi feature.
    pub fn set_mode(&mut self, bus: &mut impl SpiBus, mode: usize, val: i32) -> HwResult {
        if let Some(cmd) = command(mode, val) {
            self.write(bus, CMD, &cmd)?
        }
        Ok(())
    }

    /// Reset, upload five page-bounded SRAM regions and start hardware CRC v2.
    pub fn start(&mut self, bus: &mut (impl SpiBus + Delay), fw: &[u8]) -> HwResult {
        if fw.len() != FW_SIZE {
            return Err(BAD_IMAGE);
        }
        self.page = u32::MAX;
        self.reset(bus)?;
        for (src, mut addr, len) in REGIONS {
            let mut bytes = region(fw, src as usize, len as usize)?;
            while !bytes.is_empty() {
                let n = bytes.len().min(128 - (addr as usize & 127));
                let (chunk, rest) = bytes.split_at(n);
                self.write(bus, addr, chunk)?;
                bytes = rest;
                addr = addr.checked_add(n as u32).ok_or(HwError::Range)?;
            }
        }
        for (i, len_reg) in [0x3f118, 0x3f130].into_iter().enumerate() {
            let off = i as u32 * 4;
            self.write(bus, 0x3f128 + off, region(fw, i * 12 + 4, 3)?)?;
            self.write(bus, len_reg, region(fw, i * 12 + 8, 3)?)?;
            self.write(bus, 0x3f100 + off, region(fw, 24 + i * 4, 4)?)?;
        }
        let mut state = [0];
        self.read(bus, 0x3f30e, &mut state)?;
        self.write(bus, 0x3f30e, &[state[0] | 0x80])?;
        self.write(bus, EVENT + 0x60, &[0])?;
        self.write(bus, CMD, &[0xae])?;
        self.write(bus, 0x3f10d, &[1])?;
        for _ in 0..60 {
            bus.delay_us(10000);
            self.read(bus, EVENT + 0x60, &mut state)?;
            if (0xa1..=0xaf).contains(&state[0]) {
                let mut actual = [0; 4];
                self.read(bus, 0x3f120, &mut actual)?;
                verify_ilm(fw, actual)?;
                return self.select(bus, EVENT);
            }
        }
        Err(HwError::Timeout)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::MockSpi;
    use std::vec;

    fn seal(mut frame: [u8; BYTES]) -> [u8; BYTES] {
        frame[64] = frame[..64].iter().fold(0u8, |x, b| x.wrapping_sub(*b));
        frame
    }

    #[test]
    fn trim_whitelist() {
        for id in 0..=255 {
            assert_eq!(
                supported([id, 1, 2, 0x72, 0x66, 3]),
                [12, 13, 14, 32].contains(&id)
            )
        }
        for pos in 3..6 {
            let mut id = [12, 0, 0, 0x72, 0x66, 3];
            id[pos] ^= 1;
            assert!(!supported(id))
        }
    }

    #[test]
    fn ilm_only() {
        let mut fw = [0; 32];
        fw[24..28].copy_from_slice(&0x12345678u32.to_le_bytes());
        fw[28..].fill(0xff);
        assert_eq!(verify_ilm(&fw, [0x78, 0x56, 0x34, 0x12]), Ok(()));
        assert_eq!(verify_ilm(&fw, [0xff; 4]), Err(BAD_IMAGE));
        assert_eq!(verify_ilm(&fw[..27], [0; 4]), Err(BAD_IMAGE));
    }

    #[test]
    fn reset_invalidates_even_same_page() {
        let mut c = Controller::default();
        let mut bus = MockSpi::default();
        bus.replies.extend([3, 2, 2, 3, 2].map(|n| Ok(vec![0; n])));
        for v in [1, 0x69, 2] {
            c.write(&mut bus, 0x3f0fe, &[v]).unwrap()
        }
        assert_eq!(
            bus.log,
            [
                vec![255, 7, 225],
                vec![254, 1],
                vec![254, 105],
                vec![255, 7, 225],
                vec![254, 2]
            ]
        );
        assert!(c.select(&mut bus, EVENT).is_err());
        assert_eq!(c.page, u32::MAX);
    }

    #[test]
    fn single_full_duplex_frame() {
        let mut c = Controller::default();
        let mut bus = MockSpi::default();
        let mut rx = vec![7; 67];
        rx[2] = 9;
        bus.replies.extend([Ok(vec![0; 3]), Ok(rx)]);
        assert_eq!(c.packet(&mut bus).unwrap()[0], 9);
        assert_eq!(bus.log, [vec![255, 4, 90], vec![0; 67]]);
    }

    #[test]
    fn pressure_and_slot_order() {
        let mut p = [0; BYTES];
        p[..12].copy_from_slice(&[81, 67, 149, 0x7f, 0, 1, 10, 1, 2, 0x34, 5, 6]);
        p[62] = 4;
        p[63] = 1;
        let slots = decode(&seal(p)).unwrap();
        assert_eq!(
            slots[9],
            Slot {
                x: 1079,
                y: 2399,
                width: 1,
                pressure: 1000
            }
        );
        assert_eq!(
            slots[0],
            Slot {
                x: 19,
                y: 36,
                width: 5,
                pressure: 262
            }
        );
        assert_eq!(slots[1].pressure, 0);
        assert_eq!(decode(&[0; BYTES]), Some(Slots::default()));
    }

    #[test]
    fn reject_duplicates_overflow_bad_checksum_and_gestures() {
        let mut p = [0; BYTES];
        p[0] = 9;
        assert!(decode(&p).is_none());
        p[6] = 10;
        assert!(decode(&seal(p)).is_none());
        p[6] = 0;
        p[1] = 68;
        assert!(decode(&seal(p)).is_none());
        p[1] = 0;
        p[2] = 150;
        assert!(decode(&seal(p)).is_none());
        for head in [[120, 0, 0], [240, 1, 15]] {
            p[..3].copy_from_slice(&head);
            assert!(decode(&seal(p)).is_none());
            assert!(double_click(&seal(p)));
            let mut bad = seal(p);
            bad[64] ^= 1;
            assert!(!double_click(&bad));
        }
    }

    #[test]
    fn dt2w_blank_release_defer_irq_and_resume() {
        let mut d = Display {
            on: true,
            ..Display::default()
        };
        let mut p = [0; BYTES];
        p[0] = 9;
        d.slots = decode(&seal(p)).unwrap();
        assert_eq!(d.slots[0].pressure, 1);
        assert_eq!(d.display(false), Transition::Blank);
        assert_eq!(d.slots, Slots::default());
        assert!(!d.accept_irq());
        d.mode = PanelMode::GestureWake;
        d.pm_suspended = true;
        assert!(!d.accept_irq());
        assert!(d.pending_irq);
        assert_eq!(d.display(true), Transition::Idle);
        assert!(!d.needs_reload());
        d.pm_suspended = false;
        assert!(d.accept_irq());
        assert_eq!(d.display(true), Transition::Reload);
        d.resumed(false);
        assert_eq!(d.mode, PanelMode::DeepSleep);
        assert!(d.needs_reload() && !d.accept_irq());
        d.resumed(true);
        assert!(d.mode == PanelMode::Active && d.accept_irq());
        assert_eq!(d.display(false), Transition::Blank);
        d.mode = PanelMode::GestureWake;
        assert_eq!(d.display(true), Transition::Reload);
        d.resumed(true);
        assert!(d.mode == PanelMode::Active && d.accept_irq());
    }

    #[derive(Default)]
    struct BootBus {
        spi: MockSpi,
        delay: crate::mock::MockDelay,
        ready: bool,
        page: u32,
        writes: std::vec::Vec<(u32, std::vec::Vec<u8>)>,
    }
    impl Delay for BootBus {
        fn delay_us(&mut self, us: u32) {
            self.delay.delay_us(us)
        }
    }
    impl SpiBus for BootBus {
        fn transfer(&mut self, tx: &[u8], rx: &mut [u8]) -> HwResult {
            let mut reply = vec![0; tx.len()];
            let addr = self.page | u32::from(tx[0] & 127);
            if tx[0] == 0xff && tx.len() == 3 {
                self.page = u32::from(u16::from_be_bytes([tx[1], tx[2]])) << 7;
            } else if tx[0] & 128 != 0 {
                assert!(usize::from(tx[0] & 127) + tx.len() - 1 <= 128);
                self.writes.push((addr, tx[1..].to_vec()));
            } else {
                match addr {
                    0x3f30e => reply[2] = 3,
                    0x22d60 => reply[2] = if self.ready { 0xa1 } else { 0x80 },
                    0x3f120 => reply[2..].copy_from_slice(&[1, 2, 3, 4]),
                    _ => panic!("unexpected read {addr:x}"),
                }
            }
            self.spi.replies.push_back(Ok(reply));
            self.spi.transfer(tx, rx)
        }
    }

    #[test]
    fn boot_programs_both_crc_engines_but_reads_only_ilm() {
        let mut bus = BootBus {
            ready: true,
            ..BootBus::default()
        };
        let mut c = Controller::default();
        let mut image = vec![0; FW_SIZE];
        image[24..32].copy_from_slice(&[1, 2, 3, 4, 5, 6, 7, 8]);
        c.start(&mut bus, &image).unwrap();
        assert_eq!(bus.delay.elapsed_us, 16000);
        assert_eq!(c.page, EVENT >> 7);
        assert_eq!(bus.writes[0], (0x3f0fe, vec![0x69]));
        let mut writes = bus.writes[2..].iter();
        for (src, dst, len) in REGIONS {
            let mut off = 0;
            while off < len {
                let (addr, chunk) = writes.next().unwrap();
                assert_eq!(*addr, dst + off);
                let start = (src + off) as usize;
                assert_eq!(chunk, &image[start..start + chunk.len()]);
                off += chunk.len() as u32;
            }
            assert_eq!(off, len);
        }
        assert_eq!(
            writes.as_slice(),
            &[
                (0x3f128, vec![0; 3]),
                (0x3f118, vec![0; 3]),
                (0x3f100, vec![1, 2, 3, 4]),
                (0x3f12c, vec![0; 3]),
                (0x3f130, vec![0; 3]),
                (0x3f104, vec![5, 6, 7, 8]),
                (0x3f30e, vec![0x83]),
                (0x22d60, vec![0]),
                (0x22d50, vec![0xae]),
                (0x3f10d, vec![1])
            ]
        );
    }

    #[test]
    fn truncated_image_and_boot_timeout() {
        let mut bus = BootBus::default();
        let mut c = Controller::default();
        assert_eq!(c.start(&mut bus, &[0; 32]), Err(BAD_IMAGE));
        assert!(bus.spi.log.is_empty());
        assert_eq!(c.start(&mut bus, &vec![0; FW_SIZE]), Err(HwError::Timeout));
        assert_eq!(bus.delay.elapsed_us, 606000);
    }

    #[test]
    fn modes() {
        for (mode, val, cmd) in [
            (2, 3, [0x71, 2]),
            (3, -1, [0x70, 0]),
            (7, 4, [0x72, 3]),
            (8, 1, [0xbc, 0]),
            (8, 3, [0xbb, 0]),
            (8, 0, [0xba, 0]),
            (11, 1, [0x75, 0]),
            (11, 0, [0x76, 0]),
        ] {
            assert_eq!(command(mode, val), Some(cmd));
        }
        assert_eq!(command(14, 1), None);
    }
}
