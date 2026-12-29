mod build;
mod kmi_cmd;
mod pack;
mod pin;

use chopin_ccodec_tool::{apply_patch_bytes, assemble_pool, verify_patched_bytes, write_patch_dir};
use std::{
    collections::BTreeMap,
    env, fs,
    path::{Path, PathBuf},
    process::ExitCode,
};

type Result<T = ()> = std::result::Result<T, String>;

const USAGE: &str = "Usage: chopin <command> [options]
  audit-kmi --reference DIR --candidate DIR [--modules-dir DIR] [--json]
  depgraph --modules-dir DIR --symvers FILE [--kmi-list FILE] [--format text|markdown|json|dot]
  pack-ramdisk --dist DIR --base-ramdisk FILE --output FILE [--symvers FILE]
               [--firmware RELPATH=FILE]... [--module NAME.ko]...
               [--modules-load FILE] [--recovery-guard FILE] [--recovery-policy FILE] [--require-signed] [--allow-missing-firmware]
  pack-boot --kernel FILE --ramdisk FILE --dtb FILE --output FILE [--dtbo FILE]...
            [--cmdline STRING] [--base-boot FILE] [--page-size N]
            [--os-version A.B.C] [--os-patch-level YYYY-MM]
            [--allow-unverified-modules] (synthetic tests only, skips module signer checks)
            Default without --cmdline or --base-boot: bootopt=64S3,32N2,64N2 androidboot.serialconsole=0
            Optional flags require the matching Cargo feature or debug-cmdline:
            --debug-panic SEC (1 to 600), --debug-kmsg, --bringup-ignore-unused, --bringup-s2idle
  ccodec assemble POOL.S OUT_DIR | apply POOL.S INPUT_SO OUTPUT_SO | verify POOL.S PATCHED_SO
  gki-build --workspace DIR --dist DIR [--repo DIR] [--ksu-src DIR] [--jobs N] [--dry-run]
  drivers-build --workspace DIR --dist DIR [--target LABEL] [--jobs N] [--lab] [--thermal-98c] [--dry-run]";

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("chopin: {error}");
            ExitCode::FAILURE
        }
    }
}

fn run() -> Result {
    let argv = env::args_os()
        .skip(1)
        .map(|arg| {
            arg.into_string()
                .map_err(|_| "expected UTF-8 arguments".into())
        })
        .collect::<Result<Vec<_>>>()?;
    let (command, command_args) = argv.split_first().ok_or(USAGE)?;
    if matches!(command.as_str(), "-h" | "--help" | "help")
        || matches!(command_args, [help] if help == "--help" || help == "-h")
    {
        println!("{USAGE}");
        return Ok(());
    }
    if command == "ccodec" {
        return ccodec(command_args);
    }
    let options: &[&str] = match command.as_str() {
        "audit-kmi" => &["--reference", "--candidate", "--modules-dir", "--json"],
        "depgraph" => &["--modules-dir", "--symvers", "--kmi-list", "--format"],
        "pack-ramdisk" => &[
            "--dist",
            "--base-ramdisk",
            "--output",
            "--symvers",
            "--load-order",
            "--modules-load",
            "--recovery-guard",
            "--recovery-policy",
            "--require-signed",
            "--allow-missing-firmware",
            "--firmware",
            "--module",
        ],
        "pack-boot" => &[
            "--kernel",
            "--ramdisk",
            "--dtb",
            "--output",
            "--dtbo",
            "--cmdline",
            "--base-boot",
            "--page-size",
            "--os-version",
            "--os-patch-level",
            "--allow-unverified-modules",
            #[cfg(any(feature = "debug-panic", feature = "debug-cmdline"))]
            "--debug-panic",
            #[cfg(any(feature = "debug-kmsg", feature = "debug-cmdline"))]
            "--debug-kmsg",
            #[cfg(any(feature = "bringup-ignore-unused", feature = "debug-cmdline"))]
            "--bringup-ignore-unused",
            #[cfg(any(feature = "bringup-s2idle", feature = "debug-cmdline"))]
            "--bringup-s2idle",
        ],
        "gki-build" => &[
            "--workspace",
            "--dist",
            "--repo",
            "--ksu-src",
            "--jobs",
            "--dry-run",
        ],
        "drivers-build" => build::DRIVER_OPTIONS,
        _ => return Err(format!("unknown command {command}\n{USAGE}")),
    };
    let parsed = Args::parse(command_args, options)?;
    match command.as_str() {
        "audit-kmi" => kmi_cmd::audit(&parsed),
        "depgraph" => kmi_cmd::depgraph(&parsed),
        "pack-ramdisk" => pack::ramdisk(&parsed),
        "pack-boot" => pack::boot(&parsed),
        "gki-build" => build::gki(&parsed),
        "drivers-build" => build::drivers(&parsed),
        _ => unreachable!(),
    }
}

struct Args<'a>(BTreeMap<&'a str, Vec<&'a str>>);

impl<'a> Args<'a> {
    fn parse(argv: &'a [String], allowed: &[&str]) -> Result<Self> {
        let mut parsed = Self(BTreeMap::new());
        let mut iter = argv.iter().map(String::as_str);
        while let Some(key) = iter.next() {
            if !allowed.contains(&key) {
                return Err(format!("unexpected argument {key}"));
            }
            let values = parsed.0.entry(key).or_default();
            if !values.is_empty() && !matches!(key, "--module" | "--firmware" | "--dtbo") {
                return Err(format!("duplicate option {key}"));
            }
            let value = if matches!(
                key,
                "--json"
                    | "--dry-run"
                    | "--lab"
                    | "--thermal-98c"
                    | "--require-signed"
                    | "--allow-missing-firmware"
                    | "--allow-unverified-modules"
            ) || pack::BOOT_SWITCHES.iter().any(|&(flag, _)| key == flag)
            {
                ""
            } else {
                iter.next()
                    .filter(|value| {
                        !value.starts_with("--")
                            || (key == "--cmdline"
                                && value.split_ascii_whitespace().next() == Some("--"))
                    })
                    .ok_or_else(|| format!("missing value for {key}"))?
            };
            values.push(value);
        }
        Ok(parsed)
    }

    fn all(&self, key: &str) -> &[&'a str] {
        self.0.get(key).map_or(&[], Vec::as_slice)
    }

    fn get(&self, key: &str) -> Option<&'a str> {
        self.all(key).first().copied()
    }

    fn path(&self, key: &str) -> Result<&'a Path> {
        self.get(key)
            .filter(|s| !s.is_empty())
            .map(Path::new)
            .ok_or_else(|| format!("missing {key}"))
    }
}

fn read(path: &Path) -> Result<Vec<u8>> {
    fs::read(path).map_err(|e| format!("{}: {e}", path.display()))
}

fn read_text(path: &Path) -> Result<String> {
    fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))
}

fn write(path: &Path, bytes: &[u8]) -> Result {
    fs::write(path, bytes).map_err(|e| format!("{}: {e}", path.display()))
}

fn entries(dir: &Path) -> Result<Vec<PathBuf>> {
    let list = fs::read_dir(dir).and_then(|entries| {
        entries
            .map(|entry| entry.map(|e| e.path()))
            .collect::<std::io::Result<Vec<_>>>()
    });
    let mut paths = list.map_err(|e| format!("{}: {e}", dir.display()))?;
    paths.sort();
    Ok(paths)
}

fn ccodec(args: &[String]) -> Result {
    match args {
        [cmd, source, dir] if cmd == "assemble" => {
            write_patch_dir(&assemble_pool(Path::new(source))?, Path::new(dir))
        }
        [cmd, source, input, output] if cmd == "apply" => {
            let patches = assemble_pool(Path::new(source))?;
            write(
                Path::new(output),
                &apply_patch_bytes(&patches, &read(Path::new(input))?)?,
            )
        }
        [cmd, source, patched] if cmd == "verify" => verify_patched_bytes(
            &assemble_pool(Path::new(source))?,
            &read(Path::new(patched))?,
        ),
        _ => Err(USAGE.into()),
    }
}
