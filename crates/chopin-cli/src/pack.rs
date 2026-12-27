mod signatures;

use chopin_bootimg::{
    BootImageV2, decode_os_version, dtbo::assemble_boot_image, encode_os_version,
};
use chopin_cpio::{Entry, ramdisk::pack_checked_modules_ramdisk};
use chopin_kmi::{depgraph::DepGraph, parse_module};
use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;

use crate::{Args, Result, kmi_cmd, read, write};

pub fn ramdisk(args: &Args) -> Result {
    let output = args.path("--output")?;
    let files = kmi_cmd::modules(args.path("--dist")?, args.all("--module"))?;
    let graph = kmi_cmd::graph(&files, args.get("--symvers").map(Path::new), None)?;
    kmi_cmd::check(&graph)?;
    let firmware = args
        .all("--firmware")
        .iter()
        .map(|spec| {
            let (name, path) = spec
                .split_once('=')
                .ok_or("expected --firmware RELPATH=FILE")?;
            Ok((name.to_owned(), read(Path::new(path))?))
        })
        .collect::<Result<Vec<_>>>()?;
    let load_order = module_order(args, &graph)?;
    let packed = pack_checked_modules_ramdisk(
        &read(args.path("--base-ramdisk")?)?,
        &files,
        &load_order,
        &graph.modules_dep(),
        &firmware,
        |entries| validate_archive(entries, &firmware, args),
    )?;
    write(output, &packed)
}

fn module_order(args: &Args, graph: &DepGraph) -> Result<Vec<String>> {
    const WDT: &str = "chopin_wdt.ko";
    let order = match (args.get("--modules-load"), args.get("--load-order")) {
        (Some(_), Some(_)) => return Err("use only one of --modules-load and --load-order".into()),
        (Some(path), None) | (None, Some(path)) => crate::read_text(Path::new(path))?
            .lines()
            .map(str::trim)
            .filter(|line| !line.is_empty() && !line.starts_with('#'))
            .map(str::to_owned)
            .collect(),
        (None, None) => {
            let mut order = graph.load_order.clone();
            // Disarm the LK watchdog before slow peripheral probes.
            if let Some(index) = order.iter().position(|name| name == WDT) {
                order[..=index].rotate_right(1);
            }
            order
        }
    };
    let deps = graph.dependencies();
    let mut seen = BTreeSet::new();
    for name in &order {
        let required = deps
            .get(name)
            .ok_or_else(|| format!("--modules-load: {name} absent from selected --dist modules"))?;
        if !seen.insert(name) {
            return Err(format!("duplicate module in --modules-load: {name}"));
        }
        if let Some(dep) = required.iter().find(|dep| !seen.contains(*dep)) {
            return Err(format!(
                "--modules-load violates dependency: {name} must load after {dep}"
            ));
        }
    }
    if let Some(name) = deps.keys().find(|name| !seen.contains(*name)) {
        return Err(format!("--modules-load missing selected module {name}"));
    }
    if deps.contains_key(WDT) && order.first().is_none_or(|name| name != WDT) {
        return Err(format!("{WDT} must load first"));
    }
    Ok(order)
}

enum Stage {
    EarlyRamdisk,
    VendorRoot,
}
macro_rules! firmware_registry {
    ($($id:ident, $module:literal, $stage:ident, $name:literal;)*) => {
        const FIRMWARE: &[(&str, Stage, &std::ffi::CStr)] = &[
            $(($module, Stage::$stage, $name),)*
        ];
    };
}
include!("../../../drivers/rust/kmi/firmware_registry.rs");

fn validate_archive(
    entries: &BTreeMap<String, &Entry>,
    firmware: &[(String, Vec<u8>)],
    args: &Args,
) -> Result {
    let mut modules = BTreeSet::new();
    for (path, entry) in entries {
        let Some(stem) = path.rsplit('/').next().and_then(|s| s.strip_suffix(".ko")) else {
            continue;
        };
        let bytes = if args.get("--require-signed").is_some() {
            signatures::split_module(&entry.data)
                .map(|(payload, _)| payload)
                .ok_or_else(|| format!("{path}: missing or malformed module signature footer"))?
        } else {
            &entry.data
        };
        let module = parse_module(bytes).map_err(|e| format!("{path}: {e}"))?;
        modules.insert(stem.replace('-', "_"));
        if let Some(name) = module.module_name() {
            modules.insert(name.replace('-', "_"));
        }
    }
    for &(module, ref stage, blob) in FIRMWARE {
        let name = blob
            .to_str()
            .map_err(|_| "invalid firmware registry path")?;
        let path = format!("lib/firmware/{name}");
        match stage {
            Stage::EarlyRamdisk
                if modules.contains(module) && args.get("--allow-missing-firmware").is_none() =>
            {
                if !entries.get(&path).is_some_and(|entry| {
                    entry.mode & 0o170_000 == 0o100_000 && !entry.data.is_empty()
                }) {
                    return Err(format!(
                        "{module}.ko requires nonempty early firmware {path} (use --firmware {name}=FILE)"
                    ));
                }
            }
            Stage::VendorRoot => {
                for file in entries
                    .keys()
                    .filter_map(|p| p.strip_prefix("lib/firmware/"))
                {
                    if file.rsplit('/').next() == Some(name)
                        && !firmware.iter().any(|(explicit, _)| explicit == file)
                    {
                        return Err(format!(
                            "lib/firmware/{file} belongs in /vendor/firmware (explicit override: --firmware {file}=FILE)"
                        ));
                    }
                }
            }
            Stage::EarlyRamdisk => {}
        }
    }
    Ok(())
}

fn os_version(base: u32, version: Option<&str>, level: Option<&str>) -> Result<u32> {
    let (major, minor, patch, mut year, mut month) = decode_os_version(base);
    let mut parts = [major, minor, patch];
    if let Some(version) = version {
        let mut fields = version.split('.');
        for part in &mut parts {
            *part = fields
                .next()
                .and_then(|s| s.parse().ok())
                .filter(|&n| n <= 127)
                .ok_or("invalid --os-version (expected A.B.C with 7-bit fields)")?;
        }
        if fields.next().is_some() {
            return Err("invalid --os-version (expected A.B.C)".into());
        }
    }
    if let Some(level) = level {
        let (patch_year, patch_month) = level
            .split_once('-')
            .filter(|(y, m)| y.len() == 4 && m.len() == 2)
            .ok_or("expected --os-patch-level YYYY-MM")?;
        year = patch_year
            .parse()
            .ok()
            .filter(|n| (2000..=2127).contains(n))
            .ok_or("invalid OS patch year")?;
        month = patch_month
            .parse()
            .ok()
            .filter(|n| (1..=12).contains(n))
            .ok_or("invalid OS patch month")?;
    }
    Ok(encode_os_version(parts[0], parts[1], parts[2], year, month))
}

pub fn boot(args: &Args) -> Result {
    let output = args.path("--output")?;
    let mut template = if let Some(path) = args.get("--base-boot") {
        BootImageV2::parse(&read(Path::new(path))?)?
    } else {
        BootImageV2 {
            kernel_addr: 0x1000_8000,
            ramdisk_addr: 0x1100_0000,
            second_addr: 0x10f0_0000,
            tags_addr: 0x1000_0100,
            dtb_addr: 0x11f0_0000,
            ..BootImageV2::default()
        }
    };
    if let Some(page) = args.get("--page-size") {
        template.page_size = page.parse().map_err(|_| "invalid --page-size")?;
    }
    template.os_version = os_version(
        template.os_version,
        args.get("--os-version"),
        args.get("--os-patch-level"),
    )?;
    let cmdline = args
        .get("--cmdline")
        .map_or_else(|| template.cmdline_str(), str::to_owned);
    // Android init opens /dev/kmsg for netbpfload. Disabling the device
    // makes that open return EPERM and triggers reboot,bpfloader-failed.
    // Check the effective line, including one inherited from --base-boot.
    if cmdline
        .split_ascii_whitespace()
        .take_while(|arg| *arg != "--")
        .any(|arg| {
            arg.trim_matches('"')
                .strip_prefix("printk.devkmsg=")
                .is_some_and(|value| value.trim_matches('"') == "off")
        })
    {
        return Err("printk.devkmsg=off blocks Android bpfloader access to /dev/kmsg. Use loglevel=3 for a quiet console.".into());
    }
    let overlays = args.all("--dtbo").iter().map(Path::new).collect::<Vec<_>>();
    let image = assemble_boot_image(
        template,
        args.path("--dtb")?,
        &overlays,
        args.path("--kernel")?,
        args.path("--ramdisk")?,
        &cmdline,
        &[],
    )?;
    if args.get("--allow-unverified-modules").is_none() {
        signatures::verify(&image.kernel, &image.ramdisk)?;
    }
    write(output, &image.to_bytes()?)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn overrides_each_os_field_independently() {
        let base = encode_os_version(16, 1, 2, 2025, 12);
        assert_eq!(
            decode_os_version(os_version(base, None, Some("2026-03")).unwrap()),
            (16, 1, 2, 2026, 3)
        );
        assert_eq!(
            decode_os_version(os_version(base, Some("17.0.1"), None).unwrap()),
            (17, 0, 1, 2025, 12)
        );
        for version in ["1.2", "128.0.1", "1.2.3.4"] {
            assert!(os_version(0, Some(version), None).is_err());
        }
        for level in ["2025-13", "1999-01", "2128-12", "2026-1"] {
            assert!(os_version(0, None, Some(level)).is_err());
        }
    }
}
