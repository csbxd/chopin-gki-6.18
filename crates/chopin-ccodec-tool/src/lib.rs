//! Pool.S extraction and ELF patching helpers with no external Rust dependencies.
use std::collections::BTreeMap;
use std::fs;
use std::path::Path;
use std::process::Command;

pub const RANGES: [(usize, usize); 6] = [
    (0x33300, 0x33304),
    (0x33970, 0x33984),
    (0x339a4, 0x339d0),
    (0x33d64, 0x33d80),
    (0x33f68, 0x33f6c),
    (0x33fd0, 0x34018),
];
pub const EXPECTED_SHA256: &str =
    "814961a6a0d4ead3be56d078c2b1f8a7aee3e241e9fc995750b22aa664e0d8bd";

/// Assemble `AArch64` patch sections and check their combined SHA-256.
///
/// # Errors
/// Fails if LLVM cannot assemble the pool, a range is missing, the digest
/// differs, or temporary files cannot be created or read.
pub fn assemble_pool(source: &Path) -> Result<BTreeMap<usize, Vec<u8>>, String> {
    let temp = TempDir::new()?;
    let obj = temp.path.join("pool.o");
    let raw = temp.path.join("text");
    run(Command::new("llvm-mc")
        .args(["-triple=aarch64-linux-android", "-filetype=obj"])
        .arg(source)
        .arg("-o")
        .arg(&obj))?;
    let mut dump = std::ffi::OsString::from("--dump-section=.text=");
    dump.push(&raw);
    run(Command::new("llvm-objcopy").arg(dump).arg(&obj))?;
    let bytes = fs::read(raw).map_err(|e| e.to_string())?;
    extract_sections(&bytes)
}

fn extract_sections(bytes: &[u8]) -> Result<BTreeMap<usize, Vec<u8>>, String> {
    let mut sections = BTreeMap::new();
    for &(start, end) in &RANGES {
        sections.insert(
            start,
            bytes
                .get(start..end)
                .ok_or("assembled .text is too short")?
                .to_vec(),
        );
    }
    let mut all = Vec::new();
    for v in sections.values() {
        all.extend_from_slice(v);
    }
    let actual = hex(&sha256(&all));
    if actual != EXPECTED_SHA256 {
        return Err(format!(
            "unexpected pool update instructions: SHA-256 {actual}"
        ));
    }
    Ok(sections)
}

/// Write one file per patch, named by its decimal byte offset.
///
/// # Errors
/// Fails if the directory or any patch file cannot be written.
pub fn write_patch_dir(sections: &BTreeMap<usize, Vec<u8>>, dir: &Path) -> Result<(), String> {
    fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    for (offset, data) in sections {
        fs::write(dir.join(offset.to_string()), data).map_err(|e| e.to_string())?;
    }
    Ok(())
}

fn patch_range(start: usize, len: usize, limit: usize) -> Result<std::ops::Range<usize>, String> {
    let end = start.checked_add(len).ok_or("patch range overflow")?;
    if end > limit {
        return Err(format!("patch range {start}..{end} exceeds input"));
    }
    Ok(start..end)
}

/// # Errors
/// Fails if any patch extends beyond the input or its offset overflows.
pub fn apply_patch_bytes(
    sections: &BTreeMap<usize, Vec<u8>>,
    input: &[u8],
) -> Result<Vec<u8>, String> {
    let mut out = input.to_vec();
    for (&start, data) in sections {
        let range = patch_range(start, data.len(), input.len())?;
        out[range].copy_from_slice(data);
    }
    Ok(out)
}

/// # Errors
/// Fails on an out-of-bounds patch or mismatched instruction bytes.
pub fn verify_patched_bytes(
    sections: &BTreeMap<usize, Vec<u8>>,
    input: &[u8],
) -> Result<(), String> {
    for (&start, data) in sections {
        let range = patch_range(start, data.len(), input.len())?;
        if input[range] != data[..] {
            return Err(format!("patch at offset {start} does not match pool"));
        }
    }
    Ok(())
}

fn run(command: &mut Command) -> Result<(), String> {
    let tool = command.get_program().to_string_lossy().into_owned();
    let output = command.output().map_err(|err| format!("{tool}: {err}"))?;
    if output.status.success() {
        Ok(())
    } else {
        Err(format!(
            "{tool} failed ({}): {}",
            output.status,
            String::from_utf8_lossy(&output.stderr).trim()
        ))
    }
}

struct TempDir {
    path: std::path::PathBuf,
}
impl TempDir {
    fn new() -> Result<Self, String> {
        for n in 0..1000 {
            let p = std::env::temp_dir().join(format!("chopin-ccodec-{}-{n}", std::process::id()));
            let mut builder = fs::DirBuilder::new();
            #[cfg(unix)]
            std::os::unix::fs::DirBuilderExt::mode(&mut builder, 0o700);
            match builder.create(&p) {
                Ok(()) => return Ok(Self { path: p }),
                Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
                Err(e) => return Err(e.to_string()),
            }
        }
        Err("cannot create temporary directory".into())
    }
}
impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.path);
    }
}

const ROUND_CONSTANTS: [u32; 64] = [
    0x428a_2f98,
    0x7137_4491,
    0xb5c0_fbcf,
    0xe9b5_dba5,
    0x3956_c25b,
    0x59f1_11f1,
    0x923f_82a4,
    0xab1c_5ed5,
    0xd807_aa98,
    0x1283_5b01,
    0x2431_85be,
    0x550c_7dc3,
    0x72be_5d74,
    0x80de_b1fe,
    0x9bdc_06a7,
    0xc19b_f174,
    0xe49b_69c1,
    0xefbe_4786,
    0x0fc1_9dc6,
    0x240c_a1cc,
    0x2de9_2c6f,
    0x4a74_84aa,
    0x5cb0_a9dc,
    0x76f9_88da,
    0x983e_5152,
    0xa831_c66d,
    0xb003_27c8,
    0xbf59_7fc7,
    0xc6e0_0bf3,
    0xd5a7_9147,
    0x06ca_6351,
    0x1429_2967,
    0x27b7_0a85,
    0x2e1b_2138,
    0x4d2c_6dfc,
    0x5338_0d13,
    0x650a_7354,
    0x766a_0abb,
    0x81c2_c92e,
    0x9272_2c85,
    0xa2bf_e8a1,
    0xa81a_664b,
    0xc24b_8b70,
    0xc76c_51a3,
    0xd192_e819,
    0xd699_0624,
    0xf40e_3585,
    0x106a_a070,
    0x19a4_c116,
    0x1e37_6c08,
    0x2748_774c,
    0x34b0_bcb5,
    0x391c_0cb3,
    0x4ed8_aa4a,
    0x5b9c_ca4f,
    0x682e_6ff3,
    0x748f_82ee,
    0x78a5_636f,
    0x84c8_7814,
    0x8cc7_0208,
    0x90be_fffa,
    0xa450_6ceb,
    0xbef9_a3f7,
    0xc671_78f2,
];

/// Compute the FIPS 180-4 SHA-256 digest.
#[must_use]
pub fn sha256(input: &[u8]) -> [u8; 32] {
    let mut state: [u32; 8] = [
        0x6a09_e667,
        0xbb67_ae85,
        0x3c6e_f372,
        0xa54f_f53a,
        0x510e_527f,
        0x9b05_688c,
        0x1f83_d9ab,
        0x5be0_cd19,
    ];
    let (blocks, remainder) = input.as_chunks::<64>();
    let mut tail = [0_u8; 128];
    let padded = if remainder.len() < 56 { 64 } else { 128 };
    tail[..remainder.len()].copy_from_slice(remainder);
    tail[remainder.len()] = 0x80;
    tail[padded - 8..padded].copy_from_slice(&((input.len() as u64).wrapping_mul(8)).to_be_bytes());
    for block in blocks.iter().chain(tail[..padded].as_chunks::<64>().0) {
        let mut w = [0u32; 64];
        for (i, word) in block.as_chunks::<4>().0.iter().enumerate() {
            w[i] = u32::from_be_bytes(*word);
        }
        for i in 16..64 {
            let a = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
            let b = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16]
                .wrapping_add(a)
                .wrapping_add(w[i - 7])
                .wrapping_add(b);
        }
        let mut work = state;
        for (word, constant) in w.into_iter().zip(ROUND_CONSTANTS) {
            let sum1 =
                work[4].rotate_right(6) ^ work[4].rotate_right(11) ^ work[4].rotate_right(25);
            let choose = (work[4] & work[5]) ^ (!work[4] & work[6]);
            let t1 = work[7]
                .wrapping_add(sum1)
                .wrapping_add(choose)
                .wrapping_add(constant)
                .wrapping_add(word);
            let sum0 =
                work[0].rotate_right(2) ^ work[0].rotate_right(13) ^ work[0].rotate_right(22);
            let majority = (work[0] & work[1]) ^ (work[0] & work[2]) ^ (work[1] & work[2]);
            work.rotate_right(1);
            work[4] = work[4].wrapping_add(t1);
            work[0] = t1.wrapping_add(sum0).wrapping_add(majority);
        }
        for (value, delta) in state.iter_mut().zip(work) {
            *value = value.wrapping_add(delta);
        }
    }
    let mut out = [0u8; 32];
    for (chunk, value) in out.as_chunks_mut::<4>().0.iter_mut().zip(state) {
        *chunk = value.to_be_bytes();
    }
    out
}

fn hex(bytes: &[u8]) -> String {
    use std::fmt::Write;
    let mut output = String::with_capacity(bytes.len() * 2);
    for byte in bytes {
        write!(&mut output, "{byte:02x}").expect("writing to String cannot fail");
    }
    output
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn sha_vectors() {
        assert_eq!(
            hex(&sha256(b"")),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
        );
        assert_eq!(
            hex(&sha256(b"abc")),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        );
        assert_eq!(
            hex(&sha256(
                b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"
            )),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"
        );
    }

    #[test]
    fn apply_verify_and_files() {
        let sections = BTreeMap::from([(2, vec![1, 2]), (0x33300, vec![3, 4])]);
        let input = vec![0; 0x33302];
        let mut output = apply_patch_bytes(&sections, &input).unwrap();
        assert_eq!(&output[..5], &[0, 0, 1, 2, 0]);
        assert_eq!(&output[0x33300..], &[3, 4]);
        verify_patched_bytes(&sections, &output).unwrap();
        output[3] ^= 1;
        assert!(verify_patched_bytes(&sections, &output).is_err());
        let temp = TempDir::new().unwrap();
        let dir = temp.path.join("patches");
        write_patch_dir(&sections, &dir).unwrap();
        assert_eq!(fs::read(dir.join("2")).unwrap(), [1, 2]);
        assert_eq!(fs::read(dir.join("209664")).unwrap(), [3, 4]);
        assert_eq!(fs::read_dir(dir).unwrap().count(), 2);
    }

    #[test]
    fn rejects_invalid_ranges_and_unexpected_instructions() {
        for start in [1, usize::MAX] {
            let sections = BTreeMap::from([(start, vec![1, 2])]);
            assert!(apply_patch_bytes(&sections, &[0, 0]).is_err());
            assert!(verify_patched_bytes(&sections, &[0, 0]).is_err());
        }
        assert!(extract_sections(&[]).unwrap_err().contains("too short"));
        assert!(
            extract_sections(&vec![0; 0x34018])
                .unwrap_err()
                .contains("SHA-256")
        );
    }

    #[test]
    fn real_pool_if_tools_available() {
        for tool in ["llvm-mc", "llvm-objcopy"] {
            if Command::new(tool)
                .arg("--version")
                .output()
                .is_err_and(|err| err.kind() == std::io::ErrorKind::NotFound)
            {
                return;
            }
        }
        let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../android/ccodec/pool.S");
        let sections = assemble_pool(&source).unwrap();
        assert_eq!(sections.len(), RANGES.len());
        let mut payload = Vec::new();
        for (start, end) in RANGES {
            assert_eq!(sections[&start].len(), end - start);
            payload.extend_from_slice(&sections[&start]);
        }
        assert_eq!(hex(&sha256(&payload)), EXPECTED_SHA256);
    }
}
