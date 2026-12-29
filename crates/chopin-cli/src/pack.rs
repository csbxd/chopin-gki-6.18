mod signatures;

use chopin_bootimg::{
    BootImageV2,
    cmdline::{CmdlinePolicy, RETAIL_DEFAULT_CMDLINE, compose_cmdline, extract_chosen_bootargs},
    decode_os_version,
    dtbo::assemble_boot_image,
    encode_os_version,
};
use chopin_cpio::{
    Entry,
    ramdisk::{Recovery, pack_checked_boot_ramdisk},
};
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
    let recovery = recovery_order(graph.dependencies())?;
    let guard = match (&recovery, args.get("--recovery-guard")) {
        (Some(_), Some(path)) => read(Path::new(path))?,
        (Some(_), None) => return Err("Chopin requires --recovery-guard FILE".into()),
        (None, Some(_)) => return Err("guard needs combined Chopin recovery".into()),
        (None, None) => Vec::new(),
    };
    let policy = args
        .get("--recovery-policy")
        .map(|path| read(Path::new(path)))
        .transpose()?;
    if policy.is_some() && recovery.is_none() {
        return Err("policy needs combined Chopin recovery".into());
    }
    let packed = pack_checked_boot_ramdisk(
        &read(args.path("--base-ramdisk")?)?,
        &files,
        &load_order,
        recovery.as_deref().map(|order| Recovery {
            order,
            guard: Some(&guard),
            policy: policy.as_deref(),
        }),
        &graph.modules_dep(),
        &firmware,
        |entries| validate_archive(entries, &firmware, args),
    )?;
    write(output, &packed)
}

// Android init falls back to modules.load when recovery has no list.
// chopin_audio can return ENODEV before Android DSP resources are available.
// Apply this board policy only to a combined Chopin Android/recovery image.
fn recovery_order(deps: &BTreeMap<String, BTreeSet<String>>) -> Result<Option<Vec<String>>> {
    if !deps.contains_key("chopin_drm.ko") || !deps.contains_key("chopin_audio.ko") {
        return Ok(None);
    }
    let order = include_str!("../../../drivers/modules.recovery")
        .lines()
        .map(str::trim)
        .filter(|line| !line.is_empty() && !line.starts_with('#'))
        .map(str::to_owned)
        .collect::<Vec<_>>();
    let mut seen = BTreeSet::new();
    for name in &order {
        let required = deps
            .get(name)
            .ok_or_else(|| format!("recovery module missing: {name}"))?;
        if let Some(dep) = required.iter().find(|dep| !seen.contains(*dep)) {
            return Err(format!("recovery: {name} must load after {dep}"));
        }
        if !seen.insert(name.clone()) {
            return Err(format!("duplicate recovery module: {name}"));
        }
    }
    Ok(Some(order))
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

pub const BOOT_SWITCHES: &[(&str, &str)] = &[
    #[cfg(any(feature = "debug-kmsg", feature = "debug-cmdline"))]
    ("--debug-kmsg", "printk.devkmsg=on"),
    #[cfg(any(feature = "bringup-ignore-unused", feature = "debug-cmdline"))]
    (
        "--bringup-ignore-unused",
        "pd_ignore_unused clk_ignore_unused regulator_ignore_unused",
    ),
    #[cfg(any(feature = "bringup-s2idle", feature = "debug-cmdline"))]
    ("--bringup-s2idle", "mem_sleep_default=s2idle"),
];

pub fn boot(args: &Args) -> Result {
    let output = args.path("--output")?;
    let mut template = if let Some(path) = args.get("--base-boot") {
        BootImageV2::parse(&read(Path::new(path))?)?
    } else {
        BootImageV2 {
            kernel_addr: 0x4008_0000,
            ramdisk_addr: 0x5110_0000,
            second_addr: 0,
            tags_addr: 0x47c8_0000,
            dtb_addr: 0x47c8_0000,
            page_size: 2048,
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
    let base = match args.get("--cmdline") {
        Some(line) => line.to_owned(),
        None if args.get("--base-boot").is_some() => template.cmdline_str(),
        None => RETAIL_DEFAULT_CMDLINE.to_owned(),
    };
    let mut extras = Vec::new();
    #[cfg(any(feature = "debug-panic", feature = "debug-cmdline"))]
    if let Some(value) = args.get("--debug-panic") {
        let seconds = value
            .parse::<u16>()
            .ok()
            .filter(|s| (1..=600).contains(s))
            .ok_or("--debug-panic requires an integer from 1 to 600 seconds")?;
        extras.push(format!("panic={seconds}"));
    }
    for &(flag, option) in BOOT_SWITCHES {
        if args.get(flag).is_some() {
            extras.push(option.to_owned());
        }
    }
    let cmdline = compose_cmdline(&base, &extras);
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
    let chosen = extract_chosen_bootargs(&image.dtb)?;
    CmdlinePolicy::compiled()
        .validate_boot_cmdline(&cmdline, chosen.as_deref())
        .map_err(|errors| format!("invalid boot command line:\n  {}", errors.join("\n  ")))?;
    if args.get("--allow-unverified-modules").is_none() {
        signatures::verify(&image.kernel, &image.ramdisk)?;
    }
    write(output, &image.to_bytes()?)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recovery_is_independent_and_dependency_closed() {
        let mut deps = include_str!("../../../drivers/modules.order")
            .lines()
            .map(str::trim)
            .filter(|s| !s.is_empty() && !s.starts_with('#'))
            .map(|name| (name.to_owned(), BTreeSet::<String>::new()))
            .collect::<BTreeMap<_, _>>();
        let list = recovery_order(&deps).unwrap().unwrap();
        assert_eq!(list.first().unwrap(), "chopin_wdt.ko");
        assert_eq!(list.len(), 46);
        assert!(
            !list
                .iter()
                .any(|s| matches!(s.as_str(), "chopin_audio.ko" | "chopin_modem.ko"))
        );
        let drm = list.iter().position(|s| s == "chopin_drm.ko").unwrap();
        for supplier in [
            "chopin_cam_sensor.ko",
            "chopin_cam_isp.ko",
            "chopin_vcodec.ko",
        ] {
            assert!(list[..drm].iter().any(|s| s == supplier));
        }
        for required in [
            "chopin_drm.ko",
            "chopin_touch.ko",
            "chopin_keypad.ko",
            "mtk-pmic-keys.ko",
            "mtu3.ko",
            "ufs-mediatek.ko",
            "chopin_thermal.ko",
            "chopin_pmu.ko",
        ] {
            assert!(list.iter().any(|s| s == required));
        }
        deps.get_mut("chopin_drm.ko")
            .unwrap()
            .insert("chopin_audio.ko".into());
        assert!(recovery_order(&deps).is_err());
        deps.remove("chopin_audio.ko");
        assert!(recovery_order(&deps).unwrap().is_none());
    }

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
