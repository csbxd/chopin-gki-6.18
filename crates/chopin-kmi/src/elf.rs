//! ELF64 metadata parsing for little-endian `AArch64` kernel modules.

use std::{collections::BTreeMap, fs, path::Path};

const SIGNATURE_MARKER: &[u8] = b"~Module signature appended~\n";
const EXTENDED_VERSIONS: [(&str, &str); 2] = [
    ("__version_ext_crcs", "__version_ext_names"),
    ("__versions_ext_crcs", "__versions_ext_names"),
];

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Module {
    pub info: BTreeMap<String, Vec<String>>,
    pub versions: Vec<(u64, String)>,
    pub signed: bool,
}

impl Module {
    #[must_use]
    pub fn module_name(&self) -> Option<&str> {
        self.info.get("name")?.first().map(String::as_str)
    }

    #[must_use]
    pub fn depends(&self) -> Vec<String> {
        self.info
            .get("depends")
            .into_iter()
            .flatten()
            .flat_map(|value| value.split(','))
            .map(str::trim)
            .filter(|value| !value.is_empty())
            .map(str::to_owned)
            .collect()
    }
}

fn field<const SIZE: usize>(bytes: &[u8], offset: usize) -> Result<[u8; SIZE], String> {
    bytes
        .get(offset..)
        .and_then(<[u8]>::first_chunk)
        .copied()
        .ok_or_else(|| "truncated ELF field".into())
}

fn offset64(bytes: &[u8], offset: usize) -> Result<usize, String> {
    usize::try_from(u64::from_le_bytes(field(bytes, offset)?))
        .map_err(|_| "ELF offset overflow".into())
}

fn offset32(bytes: &[u8], offset: usize) -> Result<usize, String> {
    usize::try_from(u32::from_le_bytes(field(bytes, offset)?))
        .map_err(|_| "ELF offset overflow".into())
}

fn region(bytes: &[u8], offset: usize, size: usize) -> Result<&[u8], String> {
    let end = offset.checked_add(size).ok_or("ELF range overflow")?;
    bytes
        .get(offset..end)
        .ok_or_else(|| "truncated ELF region".into())
}

fn section_data<'a>(bytes: &'a [u8], header: &[u8]) -> Result<&'a [u8], String> {
    region(bytes, offset64(header, 24)?, offset64(header, 32)?)
}

fn c_string(bytes: &[u8]) -> Result<&str, String> {
    let end = bytes
        .iter()
        .position(|byte| *byte == 0)
        .ok_or("unterminated ELF string")?;
    std::str::from_utf8(&bytes[..end]).map_err(|error| format!("invalid ELF string: {error}"))
}

fn relevant_sections(bytes: &[u8]) -> Result<BTreeMap<&str, &[u8]>, String> {
    if bytes.len() < 64
        || !bytes.starts_with(b"\x7fELF\x02\x01")
        || u16::from_le_bytes(field(bytes, 18)?) != 183
    {
        return Err("expected ELF64 little-endian AArch64 module".into());
    }
    let table_offset = offset64(bytes, 40)?;
    let entry_size = usize::from(u16::from_le_bytes(field(bytes, 58)?));
    if table_offset == 0 || entry_size < 64 {
        return Err("invalid ELF section table".into());
    }
    let first = region(bytes, table_offset, entry_size)?;
    let count = match u16::from_le_bytes(field(bytes, 60)?) {
        0 => offset64(first, 32)?,
        value => usize::from(value),
    };
    let names_index = match u16::from_le_bytes(field(bytes, 62)?) {
        u16::MAX => offset32(first, 40)?,
        value => usize::from(value),
    };
    if names_index == 0 || names_index >= count {
        return Err("invalid ELF section name index".into());
    }
    let table_size = count
        .checked_mul(entry_size)
        .ok_or("ELF section table overflow")?;
    let table = region(bytes, table_offset, table_size)?;
    let names_header = &table[names_index * entry_size..][..entry_size];
    if u32::from_le_bytes(field(names_header, 4)?) == 8 {
        return Err("ELF section name table has no file data".into());
    }
    let names = section_data(bytes, names_header)?;
    let mut sections = BTreeMap::new();
    for header in table.chunks_exact(entry_size).skip(1) {
        let section_type = u32::from_le_bytes(field(header, 4)?);
        if matches!(section_type, 0 | 8) {
            continue;
        }
        let name_offset = offset32(header, 0)?;
        let name = c_string(
            names
                .get(name_offset..)
                .ok_or("invalid ELF section name offset")?,
        )?;
        let data = section_data(bytes, header).map_err(|error| format!("{name}: {error}"))?;
        let relevant = matches!(name, ".modinfo" | "__versions")
            || EXTENDED_VERSIONS
                .iter()
                .any(|&(crcs, names)| name == crcs || name == names);
        if relevant && sections.insert(name, data).is_some() {
            return Err(format!("duplicate ELF section {name}"));
        }
    }
    Ok(sections)
}

fn append_extended_versions(
    versions: &mut Vec<(u64, String)>,
    crcs: &[u8],
    mut names: &[u8],
) -> Result<(), String> {
    let (crcs, remainder) = crcs.as_chunks::<4>();
    if !remainder.is_empty() {
        return Err("invalid extended modversion CRC section size".into());
    }
    for crc in crcs {
        let name = c_string(names)?;
        if name.is_empty() {
            return Err("empty extended modversion name".into());
        }
        names = &names[name.len() + 1..];
        let entry = (u64::from(u32::from_le_bytes(*crc)), name.into());
        if !versions.contains(&entry) {
            versions.push(entry);
        }
    }
    if names.iter().any(|byte| *byte != 0) {
        return Err("extended modversion CRC/name count mismatch".into());
    }
    Ok(())
}

/// Read module metadata. The signature flag detects the trailer marker, not its validity.
///
/// # Errors
/// Returns an error if the ELF format or module version records are invalid.
pub fn parse_module(bytes: &[u8]) -> Result<Module, String> {
    let sections = relevant_sections(bytes)?;
    let mut info = BTreeMap::<String, Vec<String>>::new();
    let mut versions = Vec::new();
    if let Some(data) = sections.get(".modinfo") {
        for field in data.split(|byte| *byte == 0) {
            let value = String::from_utf8_lossy(field);
            if let Some((key, value)) = value.split_once('=') {
                info.entry(key.into()).or_default().push(value.into());
            }
        }
    }
    if let Some(data) = sections.get("__versions") {
        let (records, remainder) = data.as_chunks::<64>();
        if !remainder.is_empty() {
            return Err("invalid __versions section size".into());
        }
        for record in records {
            let crc = u64::from_le_bytes(field(record, 0)?);
            let name = c_string(&record[8..])?;
            if name.is_empty() {
                return Err("empty __versions symbol name".into());
            }
            versions.push((crc, name.into()));
        }
    }
    for (crc_section, name_section) in EXTENDED_VERSIONS {
        match (sections.get(crc_section), sections.get(name_section)) {
            (Some(crcs), Some(names)) => append_extended_versions(&mut versions, crcs, names)?,
            (None, None) => (),
            _ => {
                return Err(format!(
                    "unpaired extended modversion sections: {crc_section}/{name_section}"
                ));
            }
        }
    }
    Ok(Module {
        info,
        versions,
        signed: bytes.ends_with(SIGNATURE_MARKER),
    })
}

/// Read ELF module metadata from disk.
///
/// # Errors
/// Returns an error if the file cannot be read or parsed.
pub fn parse_module_file(path: &Path) -> Result<Module, String> {
    fs::read(path)
        .map_err(|error| error.to_string())
        .and_then(|bytes| parse_module(&bytes))
        .map_err(|error| format!("{}: {error}", path.display()))
}
