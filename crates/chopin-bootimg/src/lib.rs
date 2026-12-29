//! Pure Rust Android boot image v2 encoding and device-tree overlay helpers.
pub mod cmdline;
pub mod dtbo;
mod sha1;

const HEADER_SIZE: u32 = 1660;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BootImageV2 {
    pub kernel: Vec<u8>,
    pub ramdisk: Vec<u8>,
    pub second: Vec<u8>,
    pub recovery_dtbo: Vec<u8>,
    pub dtb: Vec<u8>,
    pub kernel_addr: u32,
    pub ramdisk_addr: u32,
    pub second_addr: u32,
    pub tags_addr: u32,
    pub page_size: u32,
    pub os_version: u32,
    pub name: [u8; 16],
    pub cmdline: [u8; 512],
    pub extra_cmdline: [u8; 1024],
    pub id: [u8; 32],
    pub recovery_dtbo_offset: u64,
    pub dtb_addr: u64,
}
impl Default for BootImageV2 {
    fn default() -> Self {
        Self {
            kernel: vec![],
            ramdisk: vec![],
            second: vec![],
            recovery_dtbo: vec![],
            dtb: vec![],
            kernel_addr: 0,
            ramdisk_addr: 0,
            second_addr: 0,
            tags_addr: 0,
            page_size: 4096,
            os_version: 0,
            name: [0; 16],
            cmdline: [0; 512],
            extra_cmdline: [0; 1024],
            id: [0; 32],
            recovery_dtbo_offset: 0,
            dtb_addr: 0,
        }
    }
}
impl BootImageV2 {
    /// Parse a v2 header and its page-aligned sections.
    ///
    /// # Errors
    /// Rejects invalid headers, overflowing offsets and truncated sections.
    pub fn parse(bytes: &[u8]) -> Result<Self, String> {
        if bytes.len() < HEADER_SIZE as usize || &bytes[..8] != b"ANDROID!" {
            return Err("invalid boot image".into());
        }
        let page_size = read32(bytes, 36)?;
        if page_size < HEADER_SIZE || read32(bytes, 40)? != 2 || read32(bytes, 1644)? != HEADER_SIZE
        {
            return Err("unsupported boot header".into());
        }
        let page = page_size as usize;
        let mut offset = page;
        let mut section = |size_field| -> Result<Vec<u8>, String> {
            let size = read32(bytes, size_field)? as usize;
            let end = offset.checked_add(size).ok_or("section overflow")?;
            let data = bytes.get(offset..end).ok_or("section truncated")?;
            offset = align(end, page)?;
            Ok(data.to_vec())
        };
        let mut image = Self {
            kernel: section(8)?,
            ramdisk: section(16)?,
            second: section(24)?,
            recovery_dtbo: section(1632)?,
            dtb: section(1648)?,
            page_size,
            kernel_addr: read32(bytes, 12)?,
            ramdisk_addr: read32(bytes, 20)?,
            second_addr: read32(bytes, 28)?,
            tags_addr: read32(bytes, 32)?,
            os_version: read32(bytes, 44)?,
            recovery_dtbo_offset: read64(bytes, 1636)?,
            dtb_addr: read64(bytes, 1652)?,
            ..Self::default()
        };
        image.name.copy_from_slice(&bytes[48..64]);
        image.cmdline.copy_from_slice(&bytes[64..576]);
        image.id.copy_from_slice(&bytes[576..608]);
        image.extra_cmdline.copy_from_slice(&bytes[608..1632]);
        Ok(image)
    }

    /// Join the two NUL-terminated fields before decoding UTF-8.
    #[must_use]
    pub fn cmdline_str(&self) -> String {
        let mut bytes = Vec::new();
        for field in [&self.cmdline[..], &self.extra_cmdline[..]] {
            let len = field.iter().position(|&v| v == 0).unwrap_or(field.len());
            bytes.extend_from_slice(&field[..len]);
        }
        String::from_utf8_lossy(&bytes).into_owned()
    }

    /// Split the command line like AOSP `mkbootimg` v2, with a NUL per field.
    ///
    /// # Errors
    /// Rejects embedded NULs and strings over 1534 bytes without changing the image.
    pub fn set_cmdline(&mut self, s: &str) -> Result<(), String> {
        if s.as_bytes().contains(&0) {
            return Err("cmdline contains NUL".into());
        }
        let limit = self.cmdline.len() + self.extra_cmdline.len() - 2;
        if s.len() > limit {
            return Err(format!("cmdline exceeds {limit} bytes"));
        }
        let (first, rest) = s.as_bytes().split_at(s.len().min(self.cmdline.len() - 1));
        self.cmdline.fill(0);
        self.extra_cmdline.fill(0);
        self.cmdline[..first.len()].copy_from_slice(first);
        self.extra_cmdline[..rest.len()].copy_from_slice(rest);
        Ok(())
    }

    fn sections(&self) -> [&[u8]; 5] {
        [
            &self.kernel,
            &self.ramdisk,
            &self.second,
            &self.recovery_dtbo,
            &self.dtb,
        ]
    }

    /// SHA-1 covers each unpadded section followed by its little-endian size,
    /// including a zero size for each absent section.
    #[must_use]
    pub fn compute_id(&self) -> [u8; 32] {
        let sections = self.sections();
        let sizes = sections.map(|data| data.len().to_le_bytes());
        let parts = sections
            .into_iter()
            .zip(&sizes)
            .flat_map(|(data, size)| [data, &size[..4]]);
        let mut id = [0; 32];
        id[..20].copy_from_slice(&sha1::digest(parts));
        id
    }

    fn recovery_offset(&self) -> Result<u64, String> {
        if self.page_size < HEADER_SIZE {
            return Err("page size must be at least 1660".into());
        }
        if self.recovery_dtbo.is_empty() {
            return Ok(0);
        }
        let page = self.page_size as usize;
        let mut offset = page;
        for section in [&self.kernel, &self.ramdisk, &self.second] {
            offset = offset
                .checked_add(align(section.len(), page)?)
                .ok_or("image too large")?;
        }
        Ok(offset as u64)
    }

    /// Serialize a v2 image, refreshing the ID and recovery offset in the output.
    ///
    /// # Errors
    /// Fails if the header does not fit in a page or a size cannot be represented.
    pub fn to_bytes(&self) -> Result<Vec<u8>, String> {
        let recovery_offset = self.recovery_offset()?;
        let page = self.page_size as usize;
        let sections = self.sections();
        let mut total = page;
        for section in sections {
            u32::try_from(section.len()).map_err(|_| "section too large")?;
            total = total
                .checked_add(align(section.len(), page)?)
                .ok_or("image too large")?;
        }
        let mut b = Vec::new();
        b.try_reserve_exact(total).map_err(|err| err.to_string())?;
        b.resize(page, 0);
        b[..8].copy_from_slice(b"ANDROID!");
        for (field, data) in [8, 16, 24, 1632, 1648].into_iter().zip(sections) {
            put32(&mut b, field, data.len())?;
        }
        for (field, value) in [
            (12, self.kernel_addr),
            (20, self.ramdisk_addr),
            (28, self.second_addr),
            (32, self.tags_addr),
            (36, self.page_size),
            (40, 2),
            (44, self.os_version),
            (1644, HEADER_SIZE),
        ] {
            b[field..field + 4].copy_from_slice(&value.to_le_bytes());
        }
        b[48..64].copy_from_slice(&self.name);
        b[64..576].copy_from_slice(&self.cmdline);
        b[576..608].copy_from_slice(&self.compute_id());
        b[608..1632].copy_from_slice(&self.extra_cmdline);
        b[1636..1644].copy_from_slice(&recovery_offset.to_le_bytes());
        b[1652..1660].copy_from_slice(&self.dtb_addr.to_le_bytes());
        for data in sections {
            b.extend_from_slice(data);
            b.resize(align(b.len(), page)?, 0);
        }
        Ok(b)
    }
}

fn read32(b: &[u8], o: usize) -> Result<u32, String> {
    Ok(u32::from_le_bytes(
        b.get(o..o + 4)
            .ok_or("header truncated")?
            .try_into()
            .map_err(|_| "header truncated")?,
    ))
}
fn read64(b: &[u8], o: usize) -> Result<u64, String> {
    Ok(u64::from_le_bytes(
        b.get(o..o + 8)
            .ok_or("header truncated")?
            .try_into()
            .map_err(|_| "header truncated")?,
    ))
}
fn put32(b: &mut [u8], o: usize, v: usize) -> Result<(), String> {
    let n = u32::try_from(v).map_err(|_| "section too large")?;
    b[o..o + 4].copy_from_slice(&n.to_le_bytes());
    Ok(())
}
fn align(n: usize, p: usize) -> Result<usize, String> {
    n.checked_add(p - 1)
        .map(|v| v / p * p)
        .ok_or_else(|| "image too large".into())
}

#[must_use]
pub fn encode_os_version(major: u8, minor: u8, patch: u8, year: u16, month: u8) -> u32 {
    ((u32::from(major) & 127) << 25)
        | ((u32::from(minor) & 127) << 18)
        | ((u32::from(patch) & 127) << 11)
        | ((u32::from(year.saturating_sub(2000)) & 127) << 4)
        | (u32::from(month) & 15)
}

#[must_use]
pub fn decode_os_version(v: u32) -> (u8, u8, u8, u16, u8) {
    (
        ((v >> 25) & 127) as u8,
        ((v >> 18) & 127) as u8,
        ((v >> 11) & 127) as u8,
        2000 + ((v >> 4) & 127) as u16,
        (v & 15) as u8,
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn image_round_trip_all_sections_and_mkbootimg_id() {
        let mut image = BootImageV2 {
            kernel: vec![1, 2, 3],
            ramdisk: vec![4; 4097],
            second: vec![8, 9],
            recovery_dtbo: vec![10, 11, 12],
            dtb: vec![13, 14, 15, 16, 17],
            kernel_addr: 0x1000_8000,
            ramdisk_addr: 0x1100_0000,
            second_addr: 0x10f0_0000,
            tags_addr: 0x1000_0100,
            dtb_addr: 0x11f0_0000,
            os_version: encode_os_version(17, 1, 2, 2026, 12),
            id: [0xff; 32],
            ..BootImageV2::default()
        };
        let cmdline = "x".repeat(700);
        image.set_cmdline(&cmdline).unwrap();
        let bytes = image.to_bytes().unwrap();
        let parsed = BootImageV2::parse(&bytes).unwrap();
        assert_eq!(parsed.cmdline_str(), cmdline);
        assert_eq!(decode_os_version(parsed.os_version), (17, 1, 2, 2026, 12));
        assert_eq!(&bytes[4096 * 5..4096 * 5 + 3], &[10, 11, 12]);
        image.recovery_dtbo_offset = 4096 * 5;
        image.id = [0; 32];
        image.id[..20].copy_from_slice(&[
            0xeb, 0x28, 0x30, 0xc3, 0xb0, 0xe7, 0x6b, 0x2d, 0x2a, 0xd7, 0xea, 0x16, 0xab, 0x77,
            0xaa, 0x2c, 0x9d, 0xd0, 0x7a, 0x38,
        ]);
        assert_eq!(parsed, image);
        assert_eq!(parsed.to_bytes().unwrap(), bytes);
    }

    #[test]
    fn empty_recovery_offset_is_zero_even_with_stale_header() {
        let image = BootImageV2 {
            kernel: vec![1; 3000],
            ramdisk: vec![2; 4000],
            dtb: vec![3; 5],
            recovery_dtbo_offset: 999,
            ..BootImageV2::default()
        };
        let bytes = image.to_bytes().unwrap();
        assert_eq!(&bytes[1632..1644], &[0; 12]);
        let parsed = BootImageV2::parse(&bytes).unwrap();
        assert_eq!(parsed.ramdisk, image.ramdisk);
        assert_eq!(parsed.dtb, image.dtb);
    }

    #[test]
    fn cmdline_split_termination_and_limits() {
        let mut image = BootImageV2::default();
        let text = format!("{}é{}", "a".repeat(510), "b".repeat(1022));
        image.set_cmdline(&text).unwrap();
        assert_eq!(image.cmdline[511], 0);
        assert_eq!(image.extra_cmdline[0], 0xa9);
        assert_eq!(image.extra_cmdline[1023], 0);
        assert!(image.set_cmdline(&"z".repeat(1535)).is_err());
        assert!(image.set_cmdline("x\0y").is_err());
        assert_eq!(image.cmdline_str(), text);
        image.set_cmdline("ok").unwrap();
        assert_eq!(image.cmdline_str(), "ok");
        assert_eq!(image.extra_cmdline, [0; 1024]);
    }

    #[test]
    fn invalid_headers_and_truncated_sections_are_rejected() {
        let mut image = BootImageV2 {
            page_size: 512,
            ..BootImageV2::default()
        };
        assert!(image.to_bytes().is_err());
        image.page_size = 2048;
        let mut bytes = image.to_bytes().unwrap();
        assert!(BootImageV2::parse(&bytes[..100]).is_err());
        bytes[16..20].copy_from_slice(&u32::MAX.to_le_bytes());
        assert!(BootImageV2::parse(&bytes).is_err());
    }
}
