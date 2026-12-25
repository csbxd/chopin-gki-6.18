//! Compile and merge device-tree overlays in input order.
use super::BootImageV2;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

/// # Errors
/// Returns an error if `dtc` cannot be run or compilation fails.
pub fn compile_dtso(src: &Path, out: &Path, dirs: &[&Path]) -> Result<(), String> {
    let mut c = Command::new("dtc");
    c.args(["-@", "-I", "dts", "-O", "dtb", "-o"]).arg(out);
    for d in dirs {
        c.arg("-i").arg(d);
    }
    c.arg(src);
    run(c)
}

/// # Errors
/// Returns an error if `fdtoverlay` cannot run or merge the input trees.
pub fn apply_overlays(base: &Path, overlays: &[&Path], out: &Path) -> Result<(), String> {
    let mut c = Command::new("fdtoverlay");
    c.arg("-i").arg(base).arg("-o").arg(out);
    for x in overlays {
        c.arg(x);
    }
    run(c)
}

/// Replace the template's kernel, ramdisk, DTB and command line. Preserve
/// header settings, second stage and recovery DTBO, and refresh derived fields.
/// An empty overlay list needs no external tools.
///
/// # Errors
/// Fails on unreadable inputs, invalid header or command line, unsupported
/// overlay extensions, temporary file errors or a failed device-tree tool.
pub fn assemble_boot_image(
    mut image: BootImageV2,
    base_dtb: &Path,
    overlays: &[&Path],
    kernel: &Path,
    ramdisk: &Path,
    cmdline: &str,
    include_dirs: &[&Path],
) -> Result<BootImageV2, String> {
    image.set_cmdline(cmdline)?;
    image.kernel = read(kernel)?;
    image.ramdisk = read(ramdisk)?;
    image.recovery_dtbo_offset = image.recovery_offset()?;
    image.dtb = if overlays.is_empty() {
        read(base_dtb)?
    } else {
        let temp = TempDir::new()?;
        let mut compiled = Vec::with_capacity(overlays.len());
        for (index, overlay) in overlays.iter().enumerate() {
            match overlay.extension().and_then(|ext| ext.to_str()) {
                Some("dtso") => {
                    let out = temp.path.join(format!("overlay-{index}.dtbo"));
                    compile_dtso(overlay, &out, include_dirs)?;
                    compiled.push(out);
                }
                Some("dtbo") => compiled.push(overlay.to_path_buf()),
                _ => return Err(format!("unsupported overlay: {}", overlay.display())),
            }
        }
        let out = temp.path.join("merged.dtb");
        let refs: Vec<_> = compiled.iter().map(PathBuf::as_path).collect();
        apply_overlays(base_dtb, &refs, &out)?;
        read(&out)?
    };
    image.id = image.compute_id();
    Ok(image)
}

fn read(path: &Path) -> Result<Vec<u8>, String> {
    fs::read(path).map_err(|err| format!("{}: {err}", path.display()))
}

fn run(mut command: Command) -> Result<(), String> {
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
    path: PathBuf,
}
impl TempDir {
    fn new() -> Result<Self, String> {
        for n in 0..1000 {
            let p = std::env::temp_dir().join(format!("chopin-bootimg-{}-{n}", std::process::id()));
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
        let _ = std::fs::remove_dir_all(&self.path);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn assemble_without_overlays_preserves_header_and_refreshes_id() {
        let temp = TempDir::new().unwrap();
        let kernel = temp.path.join("kernel");
        let ramdisk = temp.path.join("ramdisk");
        let dtb = temp.path.join("dtb");
        fs::write(&kernel, b"kernel").unwrap();
        fs::write(&ramdisk, b"ramdisk").unwrap();
        fs::write(&dtb, b"dtb").unwrap();
        let template = BootImageV2 {
            kernel_addr: 0x8000,
            dtb_addr: 0x1_1234_5678,
            id: [0xff; 32],
            recovery_dtbo_offset: 123,
            ..BootImageV2::default()
        };
        let image =
            assemble_boot_image(template, &dtb, &[], &kernel, &ramdisk, "quiet", &[]).unwrap();
        assert_eq!(image.kernel_addr, 0x8000);
        assert_eq!(image.dtb_addr, 0x1_1234_5678);
        assert_eq!(image.cmdline_str(), "quiet");
        assert_eq!(image.recovery_dtbo_offset, 0);
        assert_eq!(
            &image.id[..20],
            &[
                0x7b, 0xfb, 0xb9, 0xfb, 0x2b, 0x9e, 0x8d, 0xe4, 0x9a, 0xea, 0x12, 0x6a, 0x95, 0x7f,
                0xba, 0x6c, 0x04, 0x18, 0xc8, 0x56
            ]
        );
        assert_eq!(
            BootImageV2::parse(&image.to_bytes().unwrap()).unwrap(),
            image
        );
    }

    #[test]
    fn combine_dtso_and_dtbo_in_order_if_tools_available() {
        for tool in ["dtc", "fdtoverlay"] {
            if Command::new(tool)
                .arg("--version")
                .output()
                .is_err_and(|err| err.kind() == std::io::ErrorKind::NotFound)
            {
                return;
            }
        }
        let temp = TempDir::new().unwrap();
        let base = temp.path.join("base.dts");
        let dtb = temp.path.join("base.dtb");
        let first = temp.path.join("first.dtso");
        let second = temp.path.join("second.dtso");
        let compiled = temp.path.join("second.dtbo");
        fs::write(&base, "/dts-v1/; / { };").unwrap();
        fs::write(
            &first,
            r#"/dts-v1/; /plugin/; &{/} { value = "first"; source = "compiled-here"; };"#,
        )
        .unwrap();
        fs::write(
            &second,
            r#"/dts-v1/; /plugin/; &{/} { value = "second"; };"#,
        )
        .unwrap();
        compile_dtso(&base, &dtb, &[]).unwrap();
        compile_dtso(&second, &compiled, &[]).unwrap();
        let image = assemble_boot_image(
            BootImageV2::default(),
            &dtb,
            &[&first, &compiled],
            &base,
            &second,
            "",
            &[],
        )
        .unwrap();
        for expected in ["compiled-here", "second"] {
            assert!(
                image
                    .dtb
                    .windows(expected.len())
                    .any(|window| window == expected.as_bytes())
            );
        }
        assert!(!image.dtb.windows(5).any(|window| window == b"first"));
    }
}
