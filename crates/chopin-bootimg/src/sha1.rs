//! FIPS 180-4 SHA-1 for the legacy Android boot image identifier.

/// Hash discontiguous inputs without duplicating the kernel and ramdisk.
pub(super) fn digest<'a>(parts: impl IntoIterator<Item = &'a [u8]>) -> [u8; 20] {
    let mut state = [
        0x6745_2301,
        0xefcd_ab89,
        0x98ba_dcfe,
        0x1032_5476,
        0xc3d2_e1f0,
    ];
    let mut block = [0; 64];
    let mut used = 0;
    let mut length = 0u64;
    for mut data in parts {
        length += data.len() as u64;
        if used != 0 {
            let count = (64 - used).min(data.len());
            block[used..used + count].copy_from_slice(&data[..count]);
            used += count;
            if used < 64 {
                continue;
            }
            compress(&mut state, &block);
            data = &data[count..];
        }
        let (blocks, rest) = data.as_chunks::<64>();
        for full in blocks {
            compress(&mut state, full);
        }
        used = rest.len();
        block[..used].copy_from_slice(rest);
    }
    block[used] = 0x80;
    block[used + 1..].fill(0);
    if used >= 56 {
        compress(&mut state, &block);
        block.fill(0);
    }
    block[56..].copy_from_slice(&(length * 8).to_be_bytes());
    compress(&mut state, &block);
    let mut out = [0; 20];
    for (chunk, value) in out.as_chunks_mut::<4>().0.iter_mut().zip(state) {
        *chunk = value.to_be_bytes();
    }
    out
}

fn compress(state: &mut [u32; 5], block: &[u8; 64]) {
    let mut words = [0u32; 80];
    for (index, word) in block.as_chunks::<4>().0.iter().enumerate() {
        words[index] = u32::from_be_bytes(*word);
    }
    for i in 16..80 {
        words[i] = (words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16]).rotate_left(1);
    }
    let mut work = *state;
    for (index, word) in words.into_iter().enumerate() {
        let [first, b, c, d, last] = work;
        let (function, constant) = match index {
            0..=19 => ((b & c) | (!b & d), 0x5a82_7999),
            20..=39 => (b ^ c ^ d, 0x6ed9_eba1),
            40..=59 => ((b & c) | (b & d) | (c & d), 0x8f1b_bcdc),
            _ => (b ^ c ^ d, 0xca62_c1d6),
        };
        let next = first
            .rotate_left(5)
            .wrapping_add(function)
            .wrapping_add(last)
            .wrapping_add(constant)
            .wrapping_add(word);
        work = [next, first, b.rotate_left(30), c, d];
    }
    for (value, delta) in state.iter_mut().zip(work) {
        *value = value.wrapping_add(delta);
    }
}

#[cfg(test)]
mod tests {
    use super::digest;

    #[test]
    fn sha1_vectors() {
        for (input, expected) in [
            ("", "da39a3ee5e6b4b0d3255bfef95601890afd80709"),
            ("abc", "a9993e364706816aba3e25717850c26c9cd0d89d"),
            (
                "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
                "84983e441c3bd26ebaae4aa1f95129e5e54670f1",
            ),
        ] {
            let hash = digest([input.as_bytes()]);
            assert_eq!(hash, digest(input.as_bytes().chunks(1)));
            for (byte, pair) in hash.iter().zip(expected.as_bytes().as_chunks::<2>().0) {
                assert_eq!(format!("{byte:02x}").as_bytes(), pair);
            }
        }
    }
}
