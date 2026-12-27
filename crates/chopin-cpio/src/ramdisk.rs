//! Merge first-stage modules, loader metadata, and firmware into a gzipped `newc` ramdisk.

use std::collections::{BTreeMap, BTreeSet, btree_map::Entry as MapEntry};

use crate::{Entry, Record, gzip_compress, gzip_decompress, read_records, write_records};

const MODULES: &str = "lib/modules";
const FIRMWARE: &str = "lib/firmware";

/// Merge into the base ramdisk, replacing files at the same archive paths and
/// preserving unrelated entries. Module names can be basenames or `lib/modules/` paths.
///
/// # Errors
/// Returns an error for invalid gzip/CPIO data, invalid install paths, duplicate
/// inputs, or a conflicting firmware directory and file.
pub fn pack_modules_ramdisk(
    base_cpio_gz: &[u8],
    modules: &[(String, Vec<u8>)],
    load_order: &[String],
    modules_dep: &str,
    firmware: &[(String, Vec<u8>)],
) -> Result<Vec<u8>, String> {
    pack_checked_modules_ramdisk(
        base_cpio_gz,
        modules,
        load_order,
        modules_dep,
        firmware,
        |_| Ok(()),
    )
}

/// Inspect the final archive by normalized path before compression, including
/// inherited files but excluding any base entries replaced by this install.
///
/// # Errors
/// Returns merge errors or the first error from the caller's policy.
pub fn pack_checked_modules_ramdisk(
    base_cpio_gz: &[u8],
    modules: &[(String, Vec<u8>)],
    load_order: &[String],
    modules_dep: &str,
    firmware: &[(String, Vec<u8>)],
    validate: impl FnOnce(&BTreeMap<String, &Entry>) -> Result<(), String>,
) -> Result<Vec<u8>, String> {
    pack_checked_boot_ramdisk(
        base_cpio_gz,
        modules,
        load_order,
        None,
        modules_dep,
        firmware,
        validate,
    )
}

#[derive(Clone, Copy)]
pub struct Recovery<'a> {
    pub order: &'a [String],
    pub guard: Option<&'a [u8]>,
    pub policy: Option<&'a [u8]>,
}

const INIT: &str = "system/etc/init/hw/init.rc";
const GUARD: &str = "system/bin/chopin-recovery-guard";

// Recovery cannot launch a host glibc interpreter. Require a static
// AArch64 executable with at least one executable PT_LOAD segment.
fn static_guard(bytes: &[u8]) -> bool {
    let Some(header) = bytes.first_chunk::<64>() else {
        return false;
    };
    if !header.starts_with(b"\x7fELF\x02\x01")
        || !matches!(&header[16..20], [2 | 3, 0, 183, 0])
        || header[54..56] != [56, 0]
    {
        return false;
    }
    let Ok(start) = usize::try_from(u64::from_le_bytes(header[32..40].try_into().unwrap())) else {
        return false;
    };
    let size = usize::from(u16::from_le_bytes([header[56], header[57]])) * 56;
    let Some(table) = bytes.get(start..).and_then(|b| b.get(..size)) else {
        return false;
    };
    let mut executable = false;
    for ph in table.as_chunks::<56>().0 {
        if ph[..4] == 3_u32.to_le_bytes() {
            return false;
        }
        if ph[..4] == 1_u32.to_le_bytes() && ph[4] & 1 != 0 {
            executable = true;
        }
    }
    executable
}

fn install_guard(
    records: &mut [Record],
    files: &mut BTreeMap<String, Record>,
    guard: &[u8],
) -> Result<(), String> {
    if !static_guard(guard) {
        return Err("expected static AArch64 recovery guard".into());
    }
    let rc = records
        .iter_mut()
        .find(|r| archive_path(&r.entry.name) == INIT)
        .ok_or("missing recovery init.rc")?;
    let text = std::str::from_utf8(&rc.entry.data).map_err(|_| "invalid recovery init.rc")?;
    let original = "service recovery /system/bin/recovery";
    let guarded = format!("service recovery /{GUARD}");
    let mut services = text
        .lines()
        .filter(|line| line.split_whitespace().take(2).eq(["service", "recovery"]));
    let service = services.next().ok_or("missing recovery service")?;
    if services.next().is_some() || (service != original && service != guarded) {
        return Err("unexpected recovery service".into());
    }
    let mut updated = String::with_capacity(text.len());
    for line in text.split_inclusive('\n') {
        if line.trim_end() == original {
            updated.push_str(&guarded);
            updated.push('\n');
        } else {
            updated.push_str(line);
        }
    }
    rc.entry.data = updated.into_bytes();
    let mut entry = Entry::file(GUARD, guard.to_vec());
    entry.mode = 0o100_755;
    files.insert(GUARD.into(), entry.into());
    Ok(())
}

/// Like [`pack_checked_modules_ramdisk`], with an optional ordered subset for
/// recovery. When absent, preserve any recovery policy supplied by the base.
///
/// # Errors
/// Reject empty, duplicate or unknown recovery entries, in addition to the
/// archive checks made by [`pack_checked_modules_ramdisk`].
pub fn pack_checked_boot_ramdisk(
    base_cpio_gz: &[u8],
    modules: &[(String, Vec<u8>)],
    load_order: &[String],
    recovery: Option<Recovery<'_>>,
    modules_dep: &str,
    firmware: &[(String, Vec<u8>)],
    validate: impl FnOnce(&BTreeMap<String, &Entry>) -> Result<(), String>,
) -> Result<Vec<u8>, String> {
    let mut records = read_records(&gzip_decompress(base_cpio_gz)?)?;
    let (mut files, directories) = install_entries(modules, load_order, modules_dep, firmware)?;
    if let Some(Recovery {
        order,
        guard,
        policy,
    }) = recovery
    {
        if let Some(policy) = policy {
            let entry = records
                .iter_mut()
                .find(|r| archive_path(&r.entry.name) == "sepolicy")
                .ok_or("missing recovery sepolicy")?;
            // Match the binary SELinux magic, identifier and version of the base.
            if !policy.starts_with(b"\x8c\xff\x7c\xf9\x08\0\0\0SE Linux")
                || policy.len() <= 20
                || entry.entry.data.get(..20) != policy.get(..20)
                || entry.entry.mode & 0o170_000 != 0o100_000
            {
                return Err("incompatible recovery sepolicy".into());
            }
            entry.entry.data = policy.to_vec();
        }
        if let Some(guard) = guard {
            install_guard(&mut records, &mut files, guard)?;
        }
        if order.is_empty() {
            return Err("empty recovery module list".into());
        }
        let mut seen = BTreeSet::new();
        for name in order {
            if !files.contains_key(&format!("{MODULES}/{name}"))
                || !load_order.contains(name)
                || name.contains(char::is_whitespace)
                || !seen.insert(name)
            {
                return Err(format!("invalid or duplicate recovery module: {name}"));
            }
        }
        insert_file(
            &mut files,
            format!("{MODULES}/modules.load.recovery"),
            format!("{}\n", order.join("\n")).into_bytes(),
        )?;
    }
    let mut base_directories = BTreeMap::new();
    let mut paths = BTreeSet::new();
    let mut insertion = None;
    let mut kept = Vec::with_capacity(records.len());
    for mut record in records {
        let path = archive_path(&record.entry.name);
        if !paths.insert(path.clone()) {
            return Err(format!("duplicate ramdisk path: {path}"));
        }
        if path == "lib" || path.starts_with("lib/") {
            insertion.get_or_insert(kept.len());
        }
        if directories.contains(&path) {
            if record.entry.mode & 0o170_000 == 0o040_000 {
                record.entry.name.clone_from(&path);
                base_directories.insert(path, record);
            }
        } else if !files.contains_key(&path) {
            kept.push(record);
        }
    }
    let inserted_directories = directories.into_iter().map(|path| {
        base_directories
            .remove(&path)
            .unwrap_or_else(|| Entry::directory(path).into())
    });
    let insertion = insertion.unwrap_or(kept.len());
    kept.splice(insertion..insertion, inserted_directories);
    kept.extend(files.into_values());
    validate(
        &kept
            .iter()
            .map(|record| (archive_path(&record.entry.name), &record.entry))
            .collect(),
    )?;
    gzip_compress(&write_records(
        kept.iter().map(|record| (&record.entry, record.inode)),
    )?)
}

type InstallEntries = (BTreeMap<String, Record>, BTreeSet<String>);

fn install_entries(
    modules: &[(String, Vec<u8>)],
    load_order: &[String],
    modules_dep: &str,
    firmware: &[(String, Vec<u8>)],
) -> Result<InstallEntries, String> {
    let mut files = BTreeMap::new();
    let mut directories = ["lib", MODULES, FIRMWARE]
        .into_iter()
        .map(str::to_owned)
        .collect::<BTreeSet<_>>();
    for (name, bytes) in modules {
        let name = name.strip_prefix("lib/modules/").unwrap_or(name);
        if !relative_path(name)
            || name.contains('/')
            || name.strip_suffix(".ko").is_none_or(str::is_empty)
        {
            return Err(format!("invalid module filename: {name}"));
        }
        insert_file(&mut files, format!("{MODULES}/{name}"), bytes.clone())?;
    }
    let mut load = load_order.join("\n");
    if !load_order.is_empty() {
        load.push('\n');
    }
    insert_file(
        &mut files,
        format!("{MODULES}/modules.load"),
        load.into_bytes(),
    )?;
    insert_file(
        &mut files,
        format!("{MODULES}/modules.dep"),
        modules_dep.as_bytes().to_vec(),
    )?;
    for kind in ["alias", "softdep", "options", "blocklist"] {
        insert_file(&mut files, format!("{MODULES}/modules.{kind}"), Vec::new())?;
    }
    for (name, bytes) in firmware {
        if !relative_path(name) {
            return Err(format!("invalid firmware path: {name}"));
        }
        for (index, _) in name.match_indices('/') {
            directories.insert(format!("{FIRMWARE}/{}", &name[..index]));
        }
        insert_file(&mut files, format!("{FIRMWARE}/{name}"), bytes.clone())?;
    }
    if let Some(path) = files.keys().find(|path| directories.contains(*path)) {
        return Err(format!("ramdisk path is both a file and directory: {path}"));
    }
    Ok((files, directories))
}

fn insert_file(
    files: &mut BTreeMap<String, Record>,
    path: String,
    bytes: Vec<u8>,
) -> Result<(), String> {
    match files.entry(path) {
        MapEntry::Vacant(slot) => {
            let file = Entry::file(slot.key().clone(), bytes);
            slot.insert(file.into());
            Ok(())
        }
        MapEntry::Occupied(slot) => Err(format!("duplicate ramdisk install path: {}", slot.key())),
    }
}

fn archive_path(path: &str) -> String {
    path.split('/')
        .filter(|part| !matches!(*part, "" | "."))
        .collect::<Vec<_>>()
        .join("/")
}

fn relative_path(path: &str) -> bool {
    !path.as_bytes().contains(&0) && path.split('/').all(|part| !matches!(part, "" | "." | ".."))
}
