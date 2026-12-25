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
    let records = read_records(&gzip_decompress(base_cpio_gz)?)?;
    let (files, directories) = install_entries(modules, load_order, modules_dep, firmware)?;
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
