//! SVR4 `newc` archive handling and first-stage ramdisk packing.

use std::{
    collections::BTreeSet,
    io::Write as _,
    process::{Command, Stdio},
    thread,
};

pub mod ramdisk;

#[cfg(test)]
mod tests;

const MAGIC: &[u8] = b"070701";
const HEADER_LEN: usize = 110;
const TRAILER: &str = "TRAILER!!!";

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
    pub name: String,
    pub mode: u32,
    pub uid: u32,
    pub gid: u32,
    pub nlink: u32,
    pub mtime: u32,
    pub devmajor: u32,
    pub devminor: u32,
    pub rdevmajor: u32,
    pub rdevminor: u32,
    pub data: Vec<u8>,
}

impl Entry {
    #[must_use]
    pub fn file(name: impl Into<String>, data: Vec<u8>) -> Self {
        Self {
            name: name.into(),
            mode: 0o100_644,
            uid: 0,
            gid: 0,
            nlink: 1,
            mtime: 0,
            devmajor: 0,
            devminor: 0,
            rdevmajor: 0,
            rdevminor: 0,
            data,
        }
    }

    #[must_use]
    pub fn directory(name: impl Into<String>) -> Self {
        Self {
            mode: 0o040_755,
            nlink: 2,
            ..Self::file(name, Vec::new())
        }
    }
}

struct Record {
    entry: Entry,
    inode: Option<u32>,
}

impl From<Entry> for Record {
    fn from(entry: Entry) -> Self {
        Self { entry, inode: None }
    }
}

fn align(offset: usize) -> Result<usize, String> {
    offset
        .checked_next_multiple_of(4)
        .ok_or_else(|| "CPIO alignment overflow".into())
}

fn end_offset(start: usize, size: usize) -> Result<usize, String> {
    start
        .checked_add(size)
        .ok_or_else(|| "CPIO offset overflow".into())
}

fn write_entry(output: &mut Vec<u8>, entry: &Entry, inode: u32) -> Result<(), String> {
    if entry.name.is_empty() || entry.name.as_bytes().contains(&0) {
        return Err("empty CPIO name or embedded NUL".into());
    }
    let name_size =
        u32::try_from(end_offset(entry.name.len(), 1)?).map_err(|_| "CPIO name too long")?;
    let file_size = u32::try_from(entry.data.len()).map_err(|_| "CPIO file too large")?;
    let fields = [
        inode,
        entry.mode,
        entry.uid,
        entry.gid,
        entry.nlink,
        entry.mtime,
        file_size,
        entry.devmajor,
        entry.devminor,
        entry.rdevmajor,
        entry.rdevminor,
        name_size,
        0,
    ];
    output.extend_from_slice(MAGIC);
    for field in fields {
        write!(output, "{field:08x}").map_err(|error| error.to_string())?;
    }
    output.extend_from_slice(entry.name.as_bytes());
    output.push(0);
    output.resize(align(output.len())?, 0);
    output.extend_from_slice(&entry.data);
    output.resize(align(output.len())?, 0);
    Ok(())
}

/// Encode an archive of independent entries followed by a single trailer.
///
/// # Errors
/// Returns an error for reserved, invalid, or duplicate names, or unrepresentable sizes.
pub fn write_newc(entries: &[Entry]) -> Result<Vec<u8>, String> {
    write_records(entries.iter().map(|entry| (entry, None)))
}

fn write_records<'a>(
    records: impl Iterator<Item = (&'a Entry, Option<u32>)> + Clone,
) -> Result<Vec<u8>, String> {
    let assigned: BTreeSet<_> = records.clone().filter_map(|(_, inode)| inode).collect();
    let mut free = (1..=u32::MAX).filter(|inode| !assigned.contains(inode));
    let mut output = Vec::new();
    let mut names = BTreeSet::new();
    for (entry, inode) in records {
        if entry.name == TRAILER {
            return Err(format!("reserved CPIO name: {TRAILER}"));
        }
        if !names.insert(entry.name.as_str()) {
            return Err(format!("duplicate CPIO entry: {}", entry.name));
        }
        let inode = inode
            .or_else(|| free.next())
            .ok_or("CPIO inode space exhausted")?;
        write_entry(&mut output, entry, inode)?;
    }
    write_entry(
        &mut output,
        &Entry {
            mode: 0,
            ..Entry::file(TRAILER, Vec::new())
        },
        0,
    )?;
    Ok(output)
}

fn parse_fields(header: &[u8]) -> Result<[u32; 13], String> {
    let mut fields = [0; 13];
    for (value, bytes) in fields
        .iter_mut()
        .zip(header[MAGIC.len()..].as_chunks::<8>().0)
    {
        if !bytes.iter().all(u8::is_ascii_hexdigit) {
            return Err("invalid hexadecimal CPIO header field".into());
        }
        let hex = std::str::from_utf8(bytes).map_err(|error| error.to_string())?;
        *value = u32::from_str_radix(hex, 16).map_err(|error| error.to_string())?;
    }
    Ok(fields)
}

/// Parse a single `newc` archive, accepting zero padding after its trailer.
///
/// # Errors
/// Returns an error for malformed or truncated records, duplicate names, or invalid trailers.
pub fn read_newc(bytes: &[u8]) -> Result<Vec<Entry>, String> {
    Ok(read_records(bytes)?
        .into_iter()
        .map(|record| record.entry)
        .collect())
}

fn read_records(bytes: &[u8]) -> Result<Vec<Record>, String> {
    let mut records = Vec::new();
    let mut seen = BTreeSet::new();
    let mut offset = 0;
    loop {
        let header_end = end_offset(offset, HEADER_LEN)?;
        let header = bytes
            .get(offset..header_end)
            .ok_or("truncated CPIO header or missing trailer")?;
        if !header.starts_with(MAGIC) {
            return Err("invalid CPIO magic; expected 070701".into());
        }
        let [
            inode,
            mode,
            uid,
            gid,
            nlink,
            mtime,
            file_size,
            devmajor,
            devminor,
            rdevmajor,
            rdevminor,
            name_size,
            _check,
        ] = parse_fields(header)?;
        let name_size = usize::try_from(name_size).map_err(|_| "CPIO name size overflow")?;
        let file_size = usize::try_from(file_size).map_err(|_| "CPIO file size overflow")?;
        let name_end = end_offset(header_end, name_size)?;
        let raw_name = bytes
            .get(header_end..name_end)
            .ok_or("truncated CPIO name")?;
        let name_terminator = raw_name
            .iter()
            .position(|byte| *byte == 0)
            .ok_or("unterminated CPIO name")?;
        if name_terminator == 0 || raw_name[name_terminator..].iter().any(|byte| *byte != 0) {
            return Err("invalid CPIO name".into());
        }
        let name = std::str::from_utf8(&raw_name[..name_terminator])
            .map_err(|error| format!("invalid CPIO name: {error}"))?;
        let data_start = align(name_end)?;
        let data_end = end_offset(data_start, file_size)?;
        let data = bytes
            .get(data_start..data_end)
            .ok_or("truncated CPIO data")?;
        offset = align(data_end)?;
        let rest = bytes.get(offset..).ok_or("truncated CPIO padding")?;
        if name == TRAILER {
            if !data.is_empty() || rest.iter().any(|byte| *byte != 0) {
                return Err("invalid CPIO trailer or nonzero trailing data".into());
            }
            return Ok(records);
        }
        if !seen.insert(name) {
            return Err(format!("duplicate CPIO entry: {name}"));
        }
        let entry = Entry {
            name: name.into(),
            mode,
            uid,
            gid,
            nlink,
            mtime,
            devmajor,
            devminor,
            rdevmajor,
            rdevminor,
            data: data.to_vec(),
        };
        records.push(Record {
            entry,
            inode: Some(inode),
        });
    }
}

/// Compress input with the system `gzip`, without filename or timestamp metadata.
///
/// # Errors
/// Returns an error if `gzip` cannot start, fails, or encounters a pipe error.
pub fn gzip_compress(data: &[u8]) -> Result<Vec<u8>, String> {
    gzip(data, "-nc", false)
}

/// Decompress input with the system `gzip`.
///
/// # Errors
/// Returns an error if `gzip` cannot start, fails, or encounters a pipe error.
pub fn gzip_decompress(data: &[u8]) -> Result<Vec<u8>, String> {
    gzip(data, "-dc", false)
}

/// Decode gzip members of a kernel image, ignoring any appended non-gzip data.
///
/// # Errors
/// Returns an error on gzip failures including corrupt or truncated members.
pub fn gzip_decompress_kernel(data: &[u8]) -> Result<Vec<u8>, String> {
    gzip(data, "-dc", true)
}

fn gzip(data: &[u8], option: &str, allow_trailing: bool) -> Result<Vec<u8>, String> {
    let mut child = Command::new("gzip")
        .arg(option)
        .env("LC_ALL", "C")
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|error| format!("could not start gzip: {error}"))?;
    let mut stdin = child.stdin.take().ok_or("gzip stdin unavailable")?;
    thread::scope(|scope| {
        let writer = thread::Builder::new().spawn_scoped(scope, move || stdin.write_all(data));
        let writer = match writer {
            Ok(writer) => writer,
            Err(error) => {
                let _ = child.kill();
                let _ = child.wait();
                return Err(format!("could not start gzip input thread: {error}"));
            }
        };
        let result = child.wait_with_output();
        let written = writer.join().map_err(|_| "gzip input thread panicked")?;
        let output = result.map_err(|error| format!("could not read gzip output: {error}"))?;
        if !output.status.success() {
            let stderr = String::from_utf8_lossy(&output.stderr);
            // GNU gzip may close stdin before consuming the entire suffix.
            if allow_trailing
                && output.status.code() == Some(2)
                && stderr
                    .trim()
                    .ends_with("decompression OK, trailing garbage ignored")
                && (written.is_ok()
                    || written
                        .as_ref()
                        .is_err_and(|e| e.kind() == std::io::ErrorKind::BrokenPipe))
            {
                return Ok(output.stdout);
            }
            return Err(format!(
                "gzip failed ({}): {}",
                output.status,
                stderr.trim()
            ));
        }
        written.map_err(|error| format!("could not write gzip input: {error}"))?;
        Ok(output.stdout)
    })
}
