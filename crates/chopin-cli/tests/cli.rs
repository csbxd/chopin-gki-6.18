use std::{
    fs,
    os::unix::fs::PermissionsExt,
    path::{Path, PathBuf},
    process::{Command, Output},
    sync::atomic::{AtomicUsize, Ordering},
};

static NEXT: AtomicUsize = AtomicUsize::new(0);

struct Temp(PathBuf);

impl Temp {
    fn new() -> Self {
        let path = std::env::temp_dir().join(format!(
            "chopin-cli-test-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir_all(&path).unwrap();
        Self(path)
    }

    fn path(&self, name: &str) -> PathBuf {
        self.0.join(name)
    }
}

impl Drop for Temp {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

fn cli(args: &[&str]) -> Output {
    Command::new(env!("CARGO_BIN_EXE_chopin"))
        .args(args)
        .output()
        .unwrap()
}

fn text(output: &Output) -> String {
    String::from_utf8_lossy(&output.stdout).into_owned()
}

fn module(name: &str, depends: &str) -> Vec<u8> {
    let mut bytes = vec![0; 64];
    bytes[..7].copy_from_slice(b"\x7fELF\x02\x01\x01");
    bytes[16..18].copy_from_slice(&1_u16.to_le_bytes());
    bytes[18..20].copy_from_slice(&183_u16.to_le_bytes());
    bytes[20..24].copy_from_slice(&1_u32.to_le_bytes());
    bytes[52..54].copy_from_slice(&64_u16.to_le_bytes());
    bytes[58..60].copy_from_slice(&64_u16.to_le_bytes());
    bytes[60..62].copy_from_slice(&3_u16.to_le_bytes());
    bytes[62..64].copy_from_slice(&1_u16.to_le_bytes());

    let names = b"\0.shstrtab\0.modinfo\0".to_vec();
    let info_offset = u32::try_from(names.iter().position(|&b| b == b'.').unwrap() + 10).unwrap();
    let info = format!("name={name}\0depends={depends}\0");
    let name_size = names.len();
    let mut headers = vec![[0; 64]];
    headers.push(section(1, 3, 64 + info.len() as u64, name_size as u64));
    headers.push(section(info_offset, 1, 64, info.len() as u64));
    bytes.extend_from_slice(info.as_bytes());
    bytes.extend_from_slice(&names);
    let table = bytes.len();
    bytes.resize(table + headers.len() * 64, 0);
    bytes[40..48].copy_from_slice(&(table as u64).to_le_bytes());
    for (index, header) in headers.into_iter().enumerate() {
        let start = table + index * 64;
        bytes[start..start + 64].copy_from_slice(&header);
    }
    bytes
}

fn section(name: u32, kind: u32, offset: u64, size: u64) -> [u8; 64] {
    let mut header = [0; 64];
    header[..4].copy_from_slice(&name.to_le_bytes());
    header[4..8].copy_from_slice(&kind.to_le_bytes());
    header[24..32].copy_from_slice(&offset.to_le_bytes());
    header[32..40].copy_from_slice(&size.to_le_bytes());
    header
}

fn fixture_module(dir: &Path, name: &str, depends: &str) {
    fs::write(
        dir.join(name),
        module(name.trim_end_matches(".ko"), depends),
    )
    .unwrap();
}

#[test]
fn audit_kmi_text_json_and_failure_status() {
    let temp = Temp::new();
    let reference = temp.path("reference");
    let candidate = temp.path("candidate");
    fs::create_dir_all(&reference).unwrap();
    fs::create_dir_all(&candidate).unwrap();
    fs::write(
        reference.join("Module.symvers"),
        "0x1\talpha\tvmlinux\tEXPORT_SYMBOL\n",
    )
    .unwrap();
    fs::write(reference.join("abi_symbollist.raw"), "alpha\n").unwrap();
    fs::write(
        candidate.join("kernel_aarch64_Module.symvers"),
        "0x1\talpha\tvmlinux\tEXPORT_SYMBOL\n",
    )
    .unwrap();
    let ok = cli(&[
        "audit-kmi",
        "--reference",
        reference.to_str().unwrap(),
        "--candidate",
        candidate.to_str().unwrap(),
    ]);
    assert!(
        ok.status.success(),
        "{}",
        String::from_utf8_lossy(&ok.stderr)
    );
    assert!(text(&ok).contains("Present symbols: 1"));
    let json = cli(&[
        "audit-kmi",
        "--reference",
        reference.to_str().unwrap(),
        "--candidate",
        candidate.to_str().unwrap(),
        "--json",
    ]);
    assert!(json.status.success());
    assert!(text(&json).contains("\"required\": 1"));
    fs::remove_file(candidate.join("kernel_aarch64_Module.symvers")).unwrap();
    fs::write(candidate.join("vmlinux.symvers"), "").unwrap();
    let failed = cli(&[
        "audit-kmi",
        "--reference",
        reference.to_str().unwrap(),
        "--candidate",
        candidate.to_str().unwrap(),
    ]);
    assert!(!failed.status.success());
}

#[test]
fn depgraph_and_pack_ramdisk_use_modinfo_order() {
    let temp = Temp::new();
    let modules = temp.path("modules");
    fs::create_dir(&modules).unwrap();
    fixture_module(&modules, "provider.ko", "");
    fixture_module(&modules, "consumer.ko", "provider");
    let symvers = temp.path("Module.symvers");
    fs::write(&symvers, "").unwrap();
    let output = cli(&[
        "depgraph",
        "--modules-dir",
        modules.to_str().unwrap(),
        "--symvers",
        symvers.to_str().unwrap(),
        "--format",
        "json",
    ]);
    assert!(
        output.status.success(),
        "{}",
        String::from_utf8_lossy(&output.stderr)
    );
    assert!(text(&output).contains("provider.ko"));

    let base = chopin_cpio::gzip_compress(&chopin_cpio::write_newc(&[]).unwrap()).unwrap();
    let base_path = temp.path("base.cpio.gz");
    let packed_path = temp.path("packed.cpio.gz");
    fs::write(&base_path, base).unwrap();
    let packed = cli(&[
        "pack-ramdisk",
        "--dist",
        modules.to_str().unwrap(),
        "--base-ramdisk",
        base_path.to_str().unwrap(),
        "--output",
        packed_path.to_str().unwrap(),
    ]);
    assert!(
        packed.status.success(),
        "{}",
        String::from_utf8_lossy(&packed.stderr)
    );
    let archive = chopin_cpio::read_newc(
        &chopin_cpio::gzip_decompress(&fs::read(packed_path).unwrap()).unwrap(),
    )
    .unwrap();
    let load = archive
        .iter()
        .find(|entry| entry.name == "lib/modules/modules.load")
        .unwrap();
    assert_eq!(load.data, b"provider.ko\nconsumer.ko\n");
    let dep = archive
        .iter()
        .find(|entry| entry.name == "lib/modules/modules.dep")
        .unwrap();
    assert_eq!(dep.data, b"consumer.ko: provider.ko\nprovider.ko:\n");
}

#[test]
fn pack_boot_rejects_disabled_kmsg_in_template_or_override() {
    let temp = Temp::new();
    let base = temp.path("base.img");
    let output = temp.path("out.img");
    let blob = temp.path("blob");
    fs::write(&blob, b"test").unwrap();
    let mut template = chopin_bootimg::BootImageV2::default();
    template
        .set_cmdline("quiet printk.devkmsg=off loglevel=3")
        .unwrap();
    fs::write(&base, template.to_bytes().unwrap()).unwrap();
    let pack = |override_line: Option<&str>| {
        let blob = blob.to_str().unwrap();
        let mut args = vec![
            "pack-boot",
            "--base-boot",
            base.to_str().unwrap(),
            "--kernel",
            blob,
            "--dtb",
            blob,
            "--ramdisk",
            blob,
            "--output",
            output.to_str().unwrap(),
            "--allow-unverified-modules",
        ];
        if let Some(line) = override_line {
            args.extend(["--cmdline", line]);
        }
        cli(&args)
    };
    for line in [
        None,
        Some("printk.devkmsg=off"),
        Some(r#"quiet printk.devkmsg="off""#),
    ] {
        let result = pack(line);
        assert!(!result.status.success());
        assert!(String::from_utf8_lossy(&result.stderr).contains("/dev/kmsg"));
        assert!(!output.exists());
    }
    for line in [
        "loglevel=3",
        "printk.devkmsg=on loglevel=3",
        "printk.devkmsg=ratelimit",
        "quiet -- printk.devkmsg=off",
    ] {
        let result = pack(Some(line));
        assert!(
            result.status.success(),
            "{}",
            String::from_utf8_lossy(&result.stderr)
        );
    }
}

#[test]
fn pack_boot_and_build_dry_runs() {
    let temp = Temp::new();
    for (name, bytes) in [
        ("kernel", b"kernel".as_slice()),
        ("ramdisk", b"ramdisk"),
        ("dtb", b"dtb"),
    ] {
        fs::write(temp.path(name), bytes).unwrap();
    }
    let image = cli(&[
        "pack-boot",
        "--kernel",
        temp.path("kernel").to_str().unwrap(),
        "--ramdisk",
        temp.path("ramdisk").to_str().unwrap(),
        "--dtb",
        temp.path("dtb").to_str().unwrap(),
        "--output",
        temp.path("boot.img").to_str().unwrap(),
        "--allow-unverified-modules", // Opaque synthetic ramdisk above.
        "--cmdline",
        "quiet",
        "--os-version",
        "17.0.1",
        "--os-patch-level",
        "2026-12",
    ]);
    assert!(
        image.status.success(),
        "{}",
        String::from_utf8_lossy(&image.stderr)
    );
    let parsed =
        chopin_bootimg::BootImageV2::parse(&fs::read(temp.path("boot.img")).unwrap()).unwrap();
    assert_eq!(parsed.cmdline_str(), "quiet");
    assert_eq!(
        chopin_bootimg::decode_os_version(parsed.os_version),
        (17, 0, 1, 2026, 12)
    );

    let workspace = temp.path("workspace");
    fs::create_dir_all(workspace.join("tools")).unwrap();
    fs::write(workspace.join("tools/bazel"), "#!/bin/sh\nexit 0\n").unwrap();
    fs::set_permissions(
        workspace.join("tools/bazel"),
        fs::Permissions::from_mode(0o755),
    )
    .unwrap();
    fs::create_dir_all(workspace.join("common")).unwrap();
    let repo = Path::new(env!("CARGO_MANIFEST_DIR"))
        .ancestors()
        .nth(2)
        .unwrap();
    let gki = cli(&[
        "gki-build",
        "--workspace",
        workspace.to_str().unwrap(),
        "--dist",
        temp.path("gki-dist").to_str().unwrap(),
        "--repo",
        repo.to_str().unwrap(),
        "--dry-run",
    ]);
    assert!(
        gki.status.success(),
        "{}\n{}",
        text(&gki),
        String::from_utf8_lossy(&gki.stderr)
    );
    assert!(!workspace.join("chopin").exists());
    let drivers = cli(&[
        "drivers-build",
        "--workspace",
        workspace.to_str().unwrap(),
        "--dist",
        temp.path("driver-dist").to_str().unwrap(),
        "--dry-run",
    ]);
    assert!(
        drivers.status.success(),
        "{}",
        String::from_utf8_lossy(&drivers.stderr)
    );
}

fn pack_fixture(temp: &Temp, base: &[chopin_cpio::Entry], extra: &[&str]) -> Output {
    let base_path = temp.path("base.gz");
    let output = temp.path("result.gz");
    fs::write(
        &base_path,
        chopin_cpio::gzip_compress(&chopin_cpio::write_newc(base).unwrap()).unwrap(),
    )
    .unwrap();
    let mut args = vec![
        "pack-ramdisk",
        "--dist",
        temp.0.to_str().unwrap(),
        "--base-ramdisk",
        base_path.to_str().unwrap(),
        "--output",
        output.to_str().unwrap(),
    ];
    args.extend(extra);
    cli(&args)
}

fn packed_load(temp: &Temp, output: &Output) -> Vec<u8> {
    assert!(
        output.status.success(),
        "{}",
        String::from_utf8_lossy(&output.stderr)
    );
    let data = fs::read(temp.path("result.gz")).unwrap();
    chopin_cpio::read_newc(&chopin_cpio::gzip_decompress(&data).unwrap())
        .unwrap()
        .into_iter()
        .find(|e| e.name == "lib/modules/modules.load")
        .unwrap()
        .data
}

fn rejection(output: &Output, expected: &str) {
    let stderr = String::from_utf8_lossy(&output.stderr);
    assert!(
        !output.status.success() && stderr.contains(expected),
        "expected {expected}, got {stderr}"
    );
}

#[test]
fn modules_load_preserves_hardware_order_and_checks_the_selected_graph() {
    let temp = Temp::new();
    fixture_module(&temp.0, "a.ko", "");
    fixture_module(&temp.0, "z.ko", "");
    fixture_module(&temp.0, "b.ko", "z");
    fixture_module(&temp.0, "chopin_wdt.ko", "");
    let order = temp.path("modules.load");
    let args = ["--modules-load", order.to_str().unwrap()];
    let exact = b"chopin_wdt.ko\nz.ko\nb.ko\na.ko\n";
    fs::write(&order, exact).unwrap();
    assert_eq!(packed_load(&temp, &pack_fixture(&temp, &[], &args)), exact);
    assert!(packed_load(&temp, &pack_fixture(&temp, &[], &[])).starts_with(b"chopin_wdt.ko\n"));
    for (bad, reason) in [
        (
            "chopin_wdt.ko\nb.ko\nz.ko\na.ko",
            "b.ko must load after z.ko",
        ),
        (
            "a.ko\nchopin_wdt.ko\nz.ko\nb.ko",
            "chopin_wdt.ko must load first",
        ),
        ("chopin_wdt.ko\nz.ko\nb.ko\na.ko\na.ko", "duplicate"),
        ("chopin_wdt.ko\nz.ko\nb.ko\nother.ko", "other.ko absent"),
        ("chopin_wdt.ko\nz.ko\nb.ko", "missing selected module a.ko"),
    ] {
        fs::write(&order, bad).unwrap();
        rejection(&pack_fixture(&temp, &[], &args), reason);
    }
    fs::write(&order, "# selected\nz.ko\n\nb.ko\n").unwrap();
    let subset = [args[0], args[1], "--module", "b.ko", "--module", "z.ko"];
    assert_eq!(
        packed_load(&temp, &pack_fixture(&temp, &[], &subset)),
        b"z.ko\nb.ko\n"
    );
}

#[test]
fn early_firmware_must_be_present_in_final_archive() {
    for (driver, blob) in [
        ("chopin_aw8697", "aw8697_haptic.bin"),
        ("chopin_touch", "novatek_nt36672c_k10a_fw02.bin"),
    ] {
        let temp = Temp::new();
        // Even a renamed file is identified by ELF .modinfo.
        fs::write(temp.path("renamed.ko"), module(driver, "")).unwrap();
        let path = format!("./lib/firmware/{blob}");
        rejection(&pack_fixture(&temp, &[], &[]), blob);
        rejection(
            &pack_fixture(&temp, &[chopin_cpio::Entry::file(&path, vec![])], &[]),
            blob,
        );
        assert!(
            pack_fixture(&temp, &[], &["--allow-missing-firmware"])
                .status
                .success()
        );
        assert!(
            pack_fixture(&temp, &[chopin_cpio::Entry::file(path, vec![1])], &[])
                .status
                .success()
        );
        fs::write(temp.path(blob), [1]).unwrap();
        let spec = format!("{blob}={}", temp.path(blob).display());
        assert!(
            pack_fixture(&temp, &[], &["--firmware", &spec])
                .status
                .success()
        );
    }
}

#[test]
fn vendor_firmware_requires_explicit_override_even_with_missing_bypass() {
    let temp = Temp::new();
    fixture_module(&temp.0, "chopin_cam_ccu.ko", "");
    assert!(pack_fixture(&temp, &[], &[]).status.success());
    for name in ["lib3a.ccu", "chopin-lib3a.ccu"] {
        let base = [chopin_cpio::Entry::file(
            format!("lib/firmware/{name}"),
            vec![1],
        )];
        rejection(
            &pack_fixture(&temp, &base, &["--allow-missing-firmware"]),
            "/vendor/firmware",
        );
        fs::write(temp.path(name), [2]).unwrap();
        let spec = format!("{name}={}", temp.path(name).display());
        assert!(
            pack_fixture(&temp, &base, &["--firmware", &spec])
                .status
                .success()
        );
    }
}

#[test]
fn require_signed_checks_footer_structure_and_inherited_modules() {
    let temp = Temp::new();
    let args = ["--require-signed"];
    let path = temp.path("driver.ko");
    let bytes = module("driver", "");
    let marker = b"~Module signature appended~\n";
    for suffix in [&[][..], marker, &[marker.as_slice(), b"junk"].concat()] {
        fs::write(&path, [bytes.as_slice(), suffix].concat()).unwrap();
        rejection(&pack_fixture(&temp, &[], &args), "signature footer");
    }
    for size in [0_u32, u32::MAX, 3] {
        let mut signed = bytes.clone();
        signed.extend([1, 2, 3]);
        signed.extend([0, 0, 2, 0, 0, 0, 0, 0]);
        signed.extend(size.to_be_bytes());
        signed.extend(marker);
        fs::write(&path, signed).unwrap();
        if size != 3 {
            rejection(&pack_fixture(&temp, &[], &args), "signature footer");
        }
    }
    assert!(pack_fixture(&temp, &[], &args).status.success());
    let inherited = [chopin_cpio::Entry::file(
        "./lib/modules/old.ko",
        module("old", ""),
    )];
    rejection(&pack_fixture(&temp, &inherited, &args), "old.ko");
}

#[path = "cli/module_signing.rs"]
mod module_signing;
