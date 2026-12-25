use std::fs::OpenOptions;
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::Path;

pub const MISC_OFFSET: u64 = 2048;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SlotMetadata {
    pub priority: u8,
    pub tries_remaining: u8,
    pub successful_boot: bool,
    pub verity_corrupted: bool,
}

fn slot_offset(slot: char) -> Result<usize, String> {
    match slot {
        'a' => Ok(12),
        'b' => Ok(14),
        _ => Err("slot must be a or b".into()),
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BootloaderControl {
    pub bytes: [u8; 32],
}
impl BootloaderControl {
    /// # Errors
    /// Rejects blocks with the wrong length, magic or IEEE CRC-32.
    pub fn parse(bytes: &[u8]) -> Result<Self, String> {
        if bytes.len() != 32 || &bytes[4..8] != b"BCAB" {
            return Err("invalid BCAB control block".into());
        }
        if crc32(&bytes[..28])
            != u32::from_le_bytes(bytes[28..32].try_into().map_err(|_| "bad CRC")?)
        {
            return Err("bootloader_control CRC mismatch".into());
        }
        Ok(Self {
            bytes: bytes.try_into().map_err(|_| "invalid block size")?,
        })
    }

    /// # Errors
    /// Returns an error if the suffix does not identify slot A or B.
    pub fn active_slot(&self) -> Result<char, String> {
        match self.bytes[0] {
            b'_' if self.bytes[1] == b'a' => Ok('a'),
            b'_' if self.bytes[1] == b'b' => Ok('b'),
            _ => Err("invalid slot suffix".into()),
        }
    }

    /// Decode the two little-endian AOSP slot metadata bytes.
    ///
    /// # Errors
    /// The slot must be 'a' or 'b'.
    pub fn slot_metadata(&self, slot: char) -> Result<SlotMetadata, String> {
        let offset = slot_offset(slot)?;
        let flags = self.bytes[offset];
        Ok(SlotMetadata {
            priority: flags & 0x0f,
            tries_remaining: (flags >> 4) & 0x07,
            successful_boot: flags & 0x80 != 0,
            verity_corrupted: self.bytes[offset + 1] & 1 != 0,
        })
    }

    /// Select a slot for a fresh trial and keep the peer as fallback.
    ///
    /// # Errors
    /// The slot must be 'a' or 'b' and tries must be in 1..=7.
    pub fn set_active(&mut self, slot: char, tries: u8) -> Result<(), String> {
        let selected = slot_offset(slot)?;
        if !(1..=7).contains(&tries) {
            return Err("tries must be 1..7".into());
        }
        let other = if selected == 12 { 14 } else { 12 };
        self.bytes[..4].copy_from_slice(if slot == 'a' { b"_a\0\0" } else { b"_b\0\0" });
        self.bytes[selected] = 0x0f | (tries << 4);
        self.bytes[other] = (self.bytes[other] & 0xf0) | 0x0e;
        self.update_crc();
        Ok(())
    }

    /// # Errors
    /// The slot must be 'a' or 'b'.
    pub fn mark_successful(&mut self, slot: char) -> Result<(), String> {
        self.bytes[slot_offset(slot)?] |= 0x80;
        self.update_crc();
        Ok(())
    }
    fn update_crc(&mut self) {
        let checksum = crc32(&self.bytes[..28]).to_le_bytes();
        self.bytes[28..32].copy_from_slice(&checksum);
    }
}

/// # Errors
/// Fails on I/O errors or an invalid control block.
pub fn read_control(path: &Path) -> Result<BootloaderControl, String> {
    let mut f = OpenOptions::new()
        .read(true)
        .open(path)
        .map_err(|e| e.to_string())?;
    f.seek(SeekFrom::Start(MISC_OFFSET))
        .map_err(|e| e.to_string())?;
    let mut b = [0; 32];
    f.read_exact(&mut b).map_err(|e| e.to_string())?;
    BootloaderControl::parse(&b)
}

/// # Errors
/// Fails if opening, seeking, writing or syncing the misc device fails.
pub fn write_control(path: &Path, c: &BootloaderControl) -> Result<(), String> {
    let mut f = OpenOptions::new()
        .read(true)
        .write(true)
        .open(path)
        .map_err(|e| e.to_string())?;
    f.seek(SeekFrom::Start(MISC_OFFSET))
        .map_err(|e| e.to_string())?;
    f.write_all(&c.bytes).map_err(|e| e.to_string())?;
    f.sync_all().map_err(|e| e.to_string())
}
#[must_use]
pub fn crc32(data: &[u8]) -> u32 {
    let mut c = !0u32;
    for &b in data {
        c ^= u32::from(b);
        for _ in 0..8 {
            c = (c >> 1) ^ ((0u32.wrapping_sub(c & 1)) & 0xedb8_8320);
        }
    }
    !c
}

#[cfg(test)]
mod tests {
    use super::*;

    fn control() -> BootloaderControl {
        let mut b = [0u8; 32];
        b[..4].copy_from_slice(b"_a\0\0");
        b[4..8].copy_from_slice(b"BCAB");
        b[8] = 1;
        b[9] = 2;
        b[12] = 0x9e;
        b[14] = 0xef;
        let checksum = crc32(&b[..28]).to_le_bytes();
        b[28..].copy_from_slice(&checksum);
        BootloaderControl::parse(&b).unwrap()
    }

    #[test]
    fn crc32_vector() {
        assert_eq!(crc32(b"123456789"), 0xcbf4_3926);
    }

    #[test]
    fn aosp_slot_bitfield_encodings() {
        for (raw, priority, tries, successful) in [
            (0x0f, 15, 0, false),
            (0x1f, 15, 1, false),
            (0x9e, 14, 1, true),
            (0x9f, 15, 1, true),
            (0xef, 15, 6, true),
        ] {
            let mut record = control();
            record.bytes[12] = raw;
            record.bytes[13] = 0x81;
            assert_eq!(
                record.slot_metadata('a').unwrap(),
                SlotMetadata {
                    priority,
                    tries_remaining: tries,
                    successful_boot: successful,
                    verity_corrupted: true
                }
            );
        }
    }

    #[test]
    fn slot_transitions_preserve_other_fields() {
        let mut c = control();
        c.bytes[9] = 0x32;
        c.bytes[13] = 0x80;
        c.bytes[15] = 0x01;
        c.set_active('a', 7).unwrap();
        assert_eq!(&c.bytes[12..16], &[0x7f, 0x80, 0xee, 0x01]);
        assert_eq!(c.bytes[9], 0x32);
        c.set_active('a', 1).unwrap();
        c.mark_successful('a').unwrap();
        assert_eq!(c.active_slot().unwrap(), 'a');
        c.set_active('b', 1).unwrap();
        assert_eq!(c.active_slot().unwrap(), 'b');
        assert_eq!(c.bytes[12], 0x9e);
        assert_eq!(c.bytes[14], 0x1f);
        c.mark_successful('b').unwrap();
        assert_eq!(c.bytes[14], 0x9f);
        c.mark_successful('a').unwrap();
        assert_eq!(c.bytes[12], 0x9e);
    }

    #[test]
    fn invalid_updates_are_atomic() {
        let mut record = control();
        assert!(record.set_active('c', 1).is_err());
        assert!(record.set_active('a', 0).is_err());
        assert!(record.set_active('a', 8).is_err());
        assert!(record.mark_successful('c').is_err());
        assert_eq!(record, control());
    }

    #[test]
    fn corrupt_crc_rejected() {
        let mut c = control();
        c.bytes[12] ^= 1;
        assert!(BootloaderControl::parse(&c.bytes).is_err());
    }

    #[test]
    fn file_read_write_at_misc_offset() {
        let path = std::env::temp_dir().join(format!("chopin-handset-{}", std::process::id()));
        let mut file = std::fs::File::create_new(&path).unwrap();
        let mut expected = [0x5a; 4096];
        file.write_all(&expected).unwrap();
        drop(file);
        let c = control();
        write_control(&path, &c).unwrap();
        let raw = std::fs::read(&path).unwrap();
        let saved = read_control(&path).unwrap();
        std::fs::remove_file(path).unwrap();
        expected[2048..2080].copy_from_slice(&c.bytes);
        assert_eq!(raw, expected);
        assert_eq!(saved, c);
    }
}
