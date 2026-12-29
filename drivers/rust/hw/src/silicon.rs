// SPDX-License-Identifier: GPL-2.0-only
//! Calibration fields for the measured MT6891 26G26G operating points.
//! Do not infer a voltage curve from a device name, serial or speed bin alone.
#![forbid(unsafe_code)]

const WORDS: u32 = 220;
/// Byte count of the little-endian boot tag including its word count.
pub const TAG_BYTES: usize = (WORDS as usize + 1) * 4;
const EEM_BANK: u32 = 0xffff_00ff; // MDES, BDES, MTDES. Omit configuration bits.

// Word indexes start after the count. Match the EEM banks used by this
// segment's 4.14 INIT02, including both independent GPU calibration banks.
const FIELDS: &[(u8, u32, u32)] = &[
    (7, 0xff, 0x10),
    (30, 0xff, 0x10),
    (50, 0xff, 3),
    (51, EEM_BANK, 0x9555_00e0), // LL
    (52, EEM_BANK, 0x83a7_00c6), // LL mid
    (54, EEM_BANK, 0x2257_0094), // BL mid
    (55, EEM_BANK, 0xe2a4_00d4), // BL low
    (58, EEM_BANK, 0xcf52_0094), // B mid
    (59, EEM_BANK, 0x8fa5_00d4), // B low
    (63, 0xffff, 0x1b03),        // GPU DCBDET/DCMDET
    (65, EEM_BANK, 0x2711_00dc), // GPU high
    (66, EEM_BANK, 0x0719_0054), // GPU low
    (72, 15 << 21, 6 << 21),
    (132, 1 << 13, 0),
    (134, 7, 0),
    (136, 0xffff, 0xcbe6),           // BL, LL leakage
    (137, 0xffff_0000, 0xd5cb_0000), // CCI, GPU leakage
    (139, 0xff00, 70 << 8),          // B leakage
];

/// A missing tag, a different format or any uncharacterized calibration
/// must fall back to the unmodified voltage tables.
pub fn characterized(tag: &[u8]) -> bool {
    if tag.len() != TAG_BYTES || !tag.starts_with(&WORDS.to_le_bytes()) {
        return false;
    }
    FIELDS.iter().all(|&(index, mask, expected)| {
        let offset = (usize::from(index) + 1) * 4;
        let Some(&[a, b, c, d, ..]) = tag.get(offset..) else {
            return false;
        };
        u32::from_le_bytes([a, b, c, d]) & mask == expected
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_calibration_bit_matters_and_unrelated_tag_bytes_are_ignored() {
        let mut tag = [0xff; TAG_BYTES];
        tag[..4].copy_from_slice(&WORDS.to_le_bytes());
        for &(i, mask, value) in FIELDS {
            let off = (usize::from(i) + 1) * 4;
            tag[off..off + 4].copy_from_slice(&(value | !mask).to_le_bytes());
        }
        assert!(characterized(&tag));
        assert!(!characterized(&tag[..TAG_BYTES - 1]));
        assert!(!characterized(&[]));
        assert!(!characterized(&[0; TAG_BYTES]));
        for &(i, mask, _) in FIELDS {
            for bit in 0..32 {
                let mut other = tag;
                other[(usize::from(i) + 1) * 4 + bit / 8] ^= 1 << (bit % 8);
                assert_eq!(characterized(&other), mask & (1 << bit) == 0);
            }
        }
        tag[..4].copy_from_slice(&WORDS.to_be_bytes());
        assert!(!characterized(&tag));
    }
}
