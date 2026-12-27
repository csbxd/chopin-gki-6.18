//! Kleaf builds with a temporary repository link and scoped common/ staging.
use std::{
    collections::BTreeMap,
    fs,
    io::Write as _,
    os::unix::fs::symlink,
    path::{Path, PathBuf},
    process::Command,
};

use crate::{Args, Result, entries, pin, read_text};

pub const DRIVER_OPTIONS: &[&str] = &[
    "--workspace",
    "--dist",
    "--target",
    "--jobs",
    "--lab",
    "--thermal-98c",
    "--dry-run",
];

fn io(error: impl std::fmt::Display) -> String {
    error.to_string()
}

fn directory(path: &Path) -> Result<PathBuf> {
    if !path.is_dir() {
        return Err(format!("expected directory {}", path.display()));
    }
    path.canonicalize().map_err(|error| io(&error))
}

fn git(dir: &Path) -> Command {
    let mut command = Command::new("git");
    command.arg("-C").arg(dir);
    command
}

fn run(cmd: &mut Command, dry: bool) -> Result {
    if dry {
        println!("{cmd:?}");
        return Ok(());
    }
    let status = cmd.status().map_err(|e| format!("{cmd:?}: {e}"))?;
    if !status.success() {
        return Err(format!("{cmd:?} failed ({status})"));
    }
    Ok(())
}

fn capture(cmd: &mut Command) -> Result<String> {
    let output = cmd.output().map_err(|e| format!("{cmd:?}: {e}"))?;
    if !output.status.success() {
        return Err(format!(
            "{cmd:?}: {}",
            String::from_utf8_lossy(&output.stderr).trim()
        ));
    }
    String::from_utf8(output.stdout).map_err(|e| e.to_string())
}

struct Build {
    workspace: PathBuf,
    dist: PathBuf,
    jobs: Option<usize>,
    lab: bool,
    thermal_98c: bool,
    dry: bool,
}

impl Build {
    fn new(args: &Args) -> Result<Self> {
        let workspace = directory(args.path("--workspace")?)?;
        if !workspace.join("tools/bazel").is_file() {
            return Err(format!("missing {}/tools/bazel", workspace.display()));
        }
        let dist = std::path::absolute(args.path("--dist")?).map_err(io)?;
        if dist.exists() && !dist.is_dir() {
            return Err(format!("not a directory: {}", dist.display()));
        }
        let jobs = args
            .get("--jobs")
            .map(|s| s.parse().map_err(|_| "invalid --jobs"))
            .transpose()?;
        Ok(Self {
            workspace,
            dist,
            jobs,
            lab: args.get("--lab").is_some(),
            thermal_98c: args.get("--thermal-98c").is_some(),
            dry: args.get("--dry-run").is_some(),
        })
    }

    fn bazel(&self, action: &str) -> Command {
        let mut cmd = Command::new(self.workspace.join("tools/bazel"));
        cmd.current_dir(&self.workspace).arg(action);
        if let Some(n) = self.jobs {
            cmd.arg(format!("--jobs={n}"));
        }
        if self.lab {
            cmd.arg("--//chopin/drivers/rust:lab=true");
        }
        if self.thermal_98c {
            cmd.arg("--//chopin/drivers/rust:thermal_98c=true");
        }
        cmd
    }

    // DDK modules and the kernel must agree on CONFIG_USER_NS, ABI,
    // the release name and the symbol list. Preserve unrelated targets.
    fn kernel_command(&self, action: &str, chopin: bool) -> Command {
        let mut cmd = self.bazel(action);
        if chopin {
            if !self.lab {
                cmd.arg("--config=release");
            }
            cmd.args([
                "--user_kmi_symbol_lists=//chopin/gki:csbxd_kmi",
                "--defconfig_fragment=//chopin/gki:gki_defconfig",
            ]);
        }
        cmd
    }

    fn repo(&self, explicit: Option<&str>) -> Result<(PathBuf, Option<Temporary>)> {
        let link = self.workspace.join("chopin");
        let repo = match explicit {
            Some(path) => directory(Path::new(path))?,
            None if link.exists() => directory(&link)?,
            None => directory(
                Path::new(env!("CARGO_MANIFEST_DIR"))
                    .join("../..")
                    .as_path(),
            )?,
        };
        if link.exists() {
            if directory(&link)? != repo {
                return Err(format!(
                    "{} already refers to a different repository",
                    link.display()
                ));
            }
            return Ok((repo, None));
        }
        if self.dry {
            println!(
                "symlink {} -> {} for this build",
                link.display(),
                repo.display()
            );
            return Ok((repo, None));
        }
        symlink(&repo, &link).map_err(io)?;
        Ok((repo, Some(Temporary(link))))
    }
}

// Only constructed after exclusive creation, never for caller-owned paths.
struct Temporary(PathBuf);

impl Drop for Temporary {
    fn drop(&mut self) {
        let result = if self.0.is_symlink() {
            fs::remove_file(&self.0)
        } else {
            fs::remove_dir_all(&self.0)
        };
        if let Err(e) = result {
            eprintln!("cannot clean {}: {e}", self.0.display());
        }
    }
}

pub fn drivers(args: &Args) -> Result {
    let build = Build::new(args)?;
    let target = args.get("--target").unwrap_or("//chopin/drivers:dist");
    let chopin = target.starts_with("//chopin/");
    let _link = if chopin { build.repo(None)?.1 } else { None };
    run(build.kernel_command("build", chopin).arg(target), build.dry)?;
    // Ask Bazel for this target's outputs. A bazel-bin scan would include stale modules.
    let mut query = build.kernel_command("cquery", chopin);
    query.arg(target).arg("--output=files");
    if build.dry {
        run(&mut query, true)?;
        println!(
            "copy *.ko and *_Module.symvers from target outputs to {}",
            build.dist.display()
        );
        return Ok(());
    }
    let mut artifacts = BTreeMap::new();
    for line in capture(&mut query)?.lines().filter(|s| !s.is_empty()) {
        collect_artifacts(build.workspace.join(line), &mut artifacts)?;
    }
    if artifacts.is_empty() {
        return Err(format!(
            "{target} produced no .ko or *_Module.symvers artifacts"
        ));
    }
    // Fail before publishing even a partial dist.
    for &(name, nodes, imports) in INTERFACES {
        if let Some(path) = artifacts.get(name) {
            check_interface(name, &crate::read(path)?, nodes, imports)?;
        }
    }
    if let Some(path) = artifacts.get("chopin_cam_sensor.ko") {
        check_sensor(&crate::read(path)?)?;
    }
    if let Some(path) = artifacts.get("chopin_audio.ko") {
        let module = chopin_kmi::parse_module_file(path)?;
        for import in ["regmap_read", "regmap_write", "regmap_update_bits_base"] {
            if !module.versions.iter().any(|(_, name)| name == import) {
                return Err(format!(
                    "chopin_audio.ko missing versioned PMIC import {import}"
                ));
            }
        }
    }
    fs::create_dir_all(&build.dist).map_err(io)?;
    for (name, path) in artifacts {
        fs::copy(&path, build.dist.join(name)).map_err(|e| format!("{}: {e}", path.display()))?;
    }
    Ok(())
}

// Check the NUL-terminated userspace names as well as the versioned kernel
// entry points. Only check artifacts produced by the selected Kleaf target.
const INTERFACES: &[(&str, &[&str], &[&str])] = &[
    (
        "optee.ko",
        &["mitee_log"],
        &[
            "memremap",
            "memunmap",
            "proc_create_data",
            "proc_remove",
            "panic_notifier_list",
            "atomic_notifier_chain_register",
            "atomic_notifier_chain_unregister",
        ],
    ),
    (
        "mtk-smi.ko",
        &["MTK_SMI"],
        &[
            "class_create",
            "device_create",
            "cdev_add",
            "compat_ptr_ioctl",
        ],
    ),
    (
        "chopin_touch.ko",
        &[
            "touch_dev",
            "palm_sensor",
            "prox_sensor",
            "suspend_state",
            "touch_thp_noisefilter",
        ],
        &["class_create", "device_create_with_groups", "sysfs_notify"],
    ),
    (
        "chopin_pmu.ko",
        &[
            "flashlight_core",
            "flashlight_capability",
            "flashlight_charger",
            "flashlight_current",
            "flashlight_fault",
            "flashlight_pt",
            "flashlight_strobe",
            "flashlight_sw_disable",
        ],
        &[
            "class_create",
            "device_create_with_groups",
            "led_classdev_register_ext",
        ],
    ),
];

fn check_interface(name: &str, data: &[u8], nodes: &[&str], imports: &[&str]) -> Result {
    for node in nodes {
        let needle = format!("{node}\0");
        if !data.windows(needle.len()).any(|w| w == needle.as_bytes()) {
            return Err(format!("{name} missing {node}"));
        }
    }
    let module = chopin_kmi::parse_module(data)?;
    for import in imports {
        if !module
            .versions
            .iter()
            .any(|(crc, symbol)| *crc != 0 && symbol == import)
        {
            return Err(format!("{name} missing versioned import {import}"));
        }
    }
    Ok(())
}

fn check_sensor(bytes: &[u8]) -> Result {
    let contains = |name: &str| bytes.windows(name.len()).any(|w| w == name.as_bytes());
    if contains("CAM_CAL_DRV") {
        return Err("chopin_cam_sensor.ko exposes legacy CAM_CAL_DRV".into());
    }
    for slot in 0..4 {
        let node = format!("camera_eeprom{slot}");
        if !contains(&format!("{node}\0")) {
            return Err(format!("chopin_cam_sensor.ko missing {node}"));
        }
    }
    Ok(())
}

fn collect_artifacts(path: PathBuf, files: &mut BTreeMap<String, PathBuf>) -> Result {
    if path.is_dir() {
        for entry in entries(&path)? {
            if !entry.is_symlink() || !entry.is_dir() {
                collect_artifacts(entry, files)?;
            }
        }
    } else if let Some(name) = path.file_name().and_then(|s| s.to_str())
        && (Path::new(name)
            .extension()
            .is_some_and(|ext| ext.eq_ignore_ascii_case("ko"))
            || name.ends_with("_Module.symvers"))
    {
        if let Some(other) = files.get(name)
            && other != &path
        {
            return Err(format!("multiple artifacts named {name}"));
        }
        files.insert(name.into(), path);
    }
    Ok(())
}

struct Common<'a> {
    dir: &'a Path,
    created: Vec<PathBuf>,
    active: bool,
}

impl<'a> Common<'a> {
    fn begin(dir: &'a Path, dry: bool) -> Result<Self> {
        if !dry {
            if !dir.join(".git").exists() {
                return Err(format!("expected a git checkout at {}", dir.display()));
            }
            run(
                git(dir).args(["diff", "--quiet", "--cached", "HEAD", "--", "."]),
                false,
            )
            .and_then(|()| run(git(dir).args(["diff", "--quiet", "--", "."]), false))
            .map_err(|e| format!("common/ must have clean tracked files: {e}"))?;
            run(
                git(dir).args([
                    "ls-files",
                    "--error-unmatch",
                    "--",
                    "drivers/Kconfig",
                    "drivers/Makefile",
                ]),
                false,
            )?;
        }
        Ok(Self {
            dir,
            created: Vec::new(),
            active: !dry,
        })
    }

    fn apply(&mut self, patch: &Path) -> Result {
        let mut cmd = git(self.dir);
        cmd.arg("apply").arg(patch);
        if !self.active {
            return run(&mut cmd, true);
        }
        // checkout restores tracked paths, but a patch can also create files.
        let stats = capture(git(self.dir).args(["apply", "--numstat", "-z"]).arg(patch))?;
        let added = stats
            .split_terminator('\0')
            .filter_map(|row| row.splitn(3, '\t').nth(2))
            .map(|name| self.dir.join(name))
            .filter(|p| !p.exists() && !p.is_symlink())
            .collect::<Vec<_>>();
        // `git apply --numstat` above performs the apply and provides the
        // names needed to remove any files created by a patch.
        self.created.extend(added);
        Ok(())
    }

    fn restore(&mut self) -> Result {
        for path in &self.created {
            if path.exists() || path.is_symlink() {
                fs::remove_file(path).map_err(io)?;
            }
        }
        run(git(self.dir).args(["checkout", "--", "."]), !self.active)?;
        self.active = false;
        Ok(())
    }
}

impl Drop for Common<'_> {
    fn drop(&mut self) {
        if self.active
            && let Err(e) = self.restore()
        {
            eprintln!("failed to restore common/: {e}");
        }
    }
}

fn patches(repo: &Path) -> Result<Vec<PathBuf>> {
    let paths: Vec<_> = entries(&repo.join("gki/patches"))?
        .into_iter()
        .filter(|p| p.extension().is_some_and(|ext| ext == "patch"))
        .collect();
    if paths.is_empty() {
        return Err("no gki/patches/*.patch files".into());
    }
    for path in &paths {
        // Parse patch syntax without needing the kernel sources or modifying an index.
        capture(git(repo).args(["apply", "--stat"]).arg(path))?;
    }
    Ok(paths)
}

pub fn gki(args: &Args) -> Result {
    let build = Build::new(args)?;
    let common = directory(&build.workspace.join("common"))?;
    let (repo, _link) = build.repo(args.get("--repo"))?;
    let patches = patches(&repo)?;
    let pin_path = repo.join("gki/ksu/pin.toml");
    let pin =
        pin::parse(&read_text(&pin_path)?).map_err(|e| format!("{}: {e}", pin_path.display()))?;
    let source = args
        .get("--ksu-src")
        .map(PathBuf::from)
        .or_else(|| pin.path.as_ref().map(|s| repo.join(s)));
    let mut tree = Common::begin(&common, build.dry)?;
    for patch in patches {
        tree.apply(&patch)?;
    }
    let stage = stage_ksu(&common, &pin, source.as_deref(), build.dry)?;
    let mut cmd = build.kernel_command("run", true);
    cmd.args(["//common:kernel_aarch64_dist", "--"])
        .arg(format!("--destdir={}", build.dist.display()));
    run(&mut cmd, build.dry)?;
    if build.dry {
        println!("remove temporary common/drivers/chopin_ksu");
    }
    drop(stage);
    tree.restore()
}

struct KsuStage {
    link: Option<PathBuf>,
    temp: Option<Temporary>,
    saved: Option<Vec<(PathBuf, Vec<u8>)>>,
}

fn stage_ksu(common: &Path, pin: &pin::Pin, source: Option<&Path>, dry: bool) -> Result<KsuStage> {
    let source = source.map(Path::to_owned);
    if let Some(path) = &source
        && !path.is_dir()
    {
        return Err(format!(
            "KernelSU path is not a directory: {}",
            path.display()
        ));
    }
    if dry {
        if let Some(path) = source {
            println!("stage KernelSU from {}", path.display());
        } else {
            println!(
                "clone KernelSU {} at {}",
                pin.repo.as_deref().unwrap_or(""),
                pin.revision.as_deref().unwrap_or("")
            );
        }
        println!("stage common/drivers/chopin_ksu");
        return Ok(KsuStage {
            link: None,
            temp: None,
            saved: None,
        });
    }
    let owned = if let Some(path) = source {
        (path, None)
    } else {
        let repo = pin.repo.as_deref().ok_or("KernelSU repo is missing")?;
        let revision = pin
            .revision
            .as_deref()
            .ok_or("KernelSU revision is missing")?;
        let temp_path =
            std::env::temp_dir().join(format!("chopin-kernelsu-{}", std::process::id()));
        if temp_path.exists() {
            fs::remove_dir_all(&temp_path).map_err(io)?;
        }
        let mut cmd = Command::new("git");
        cmd.args(["clone", "--depth=1", repo]).arg(&temp_path);
        run(&mut cmd, false)?;
        run(git(&temp_path).args(["checkout", revision]), false)?;
        (temp_path.clone(), Some(Temporary(temp_path)))
    };
    let link = common.join("drivers/chopin_ksu");
    if link.exists() || link.is_symlink() {
        return Err(format!(
            "KernelSU staging path already exists: {}",
            link.display()
        ));
    }
    let drivers = common.join("drivers");
    let config = drivers.join("Kconfig");
    let make = drivers.join("Makefile");
    let saved = vec![
        (config.clone(), fs::read(&config).map_err(io)?),
        (make.clone(), fs::read(&make).map_err(io)?),
    ];
    if let Err(error) = symlink(owned.0.join("kernel"), &link) {
        return Err(error.to_string());
    }
    let stage_result = (|| {
        let mut config_file = fs::OpenOptions::new()
            .append(true)
            .open(&config)
            .map_err(io)?;
        writeln!(config_file, "\nsource \"chopin_ksu/Kconfig\"").map_err(io)?;
        let mut make_file = fs::OpenOptions::new()
            .append(true)
            .open(&make)
            .map_err(io)?;
        writeln!(make_file, "\nobj-$(CONFIG_KSU) += chopin_ksu/").map_err(io)?;
        Ok(())
    })();
    if let Err(error) = stage_result {
        let _ = fs::remove_file(&link);
        for (path, bytes) in &saved {
            let _ = fs::write(path, bytes);
        }
        return Err(error);
    }
    Ok(KsuStage {
        link: Some(link),
        temp: owned.1,
        saved: Some(saved),
    })
}

impl Drop for KsuStage {
    fn drop(&mut self) {
        if let Some(saved) = &self.saved {
            for (path, bytes) in saved {
                if let Err(error) = fs::write(path, bytes) {
                    eprintln!("cannot restore {}: {error}", path.display());
                }
            }
        }
        if let Some(link) = &self.link {
            let _ = fs::remove_file(link);
        }
        if let Some(temp) = self.temp.take() {
            drop(temp);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parity_rejects_missing_and_partial_node_names_before_dist_copy() {
        for &(module, nodes, imports) in INTERFACES {
            let mut data = Vec::new();
            for name in nodes {
                data.extend(name.as_bytes());
                data.extend(b"_old\0");
                let err = check_interface(module, &data, nodes, imports).unwrap_err();
                assert_eq!(err, format!("{module} missing {name}"));
                data.extend(name.as_bytes());
                data.push(0);
            }
            // A file containing just the names is still not an ELF module.
            assert!(check_interface(module, &data, nodes, imports).is_err());
        }
    }

    #[test]
    fn sensor_requires_all_four_nodes_without_legacy_alias() {
        let mut strings = b"camera_eeprom0\0camera_eeprom1\0camera_eeprom2\0".to_vec();
        assert!(
            check_sensor(&strings)
                .unwrap_err()
                .contains("camera_eeprom3")
        );
        strings.extend(b"camera_eeprom3\0");
        check_sensor(&strings).unwrap();
        strings.extend(b"CAM_CAL_DRV\0");
        assert!(check_sensor(&strings).unwrap_err().contains("CAM_CAL_DRV"));
    }

    #[test]
    fn csbxd_release_flags_match_for_kernel_modules_and_queries() {
        let build = Build {
            workspace: PathBuf::from("/workspace"),
            dist: PathBuf::from("/dist"),
            jobs: None,
            lab: false,
            thermal_98c: false,
            dry: true,
        };
        for action in ["run", "build", "cquery"] {
            let cmd = build.kernel_command(action, true);
            assert_eq!(
                cmd.get_args().collect::<Vec<_>>(),
                vec![
                    action,
                    "--config=release",
                    "--user_kmi_symbol_lists=//chopin/gki:csbxd_kmi",
                    "--defconfig_fragment=//chopin/gki:gki_defconfig",
                ]
            );
            assert_eq!(
                build
                    .kernel_command(action, false)
                    .get_args()
                    .collect::<Vec<_>>(),
                vec![action]
            );
        }
    }

    #[test]
    fn driver_profile_applies_to_build_and_query() {
        for lab in [false, true] {
            let build = Build {
                workspace: PathBuf::from("/workspace"),
                dist: PathBuf::from("/dist"),
                jobs: Some(4),
                lab,
                thermal_98c: false,
                dry: true,
            };
            for action in ["build", "cquery"] {
                let cmd = build.bazel(action);
                let args: Vec<_> = cmd.get_args().collect();
                let mut expected = vec![action, "--jobs=4"];
                if lab {
                    expected.push("--//chopin/drivers/rust:lab=true");
                }
                assert_eq!(args, expected);
            }
        }
    }

    #[test]
    fn thermal_98c_build_and_query_are_independent_of_lab() {
        for lab in [false, true] {
            let build = Build {
                workspace: PathBuf::from("/workspace"),
                dist: PathBuf::from("/dist"),
                jobs: None,
                lab,
                thermal_98c: true,
                dry: true,
            };
            for action in ["build", "cquery"] {
                let mut expected = vec![action];
                if lab {
                    expected.push("--//chopin/drivers/rust:lab=true");
                }
                expected.push("--//chopin/drivers/rust:thermal_98c=true");
                assert_eq!(build.bazel(action).get_args().collect::<Vec<_>>(), expected);
            }
        }
    }

    #[test]
    fn thermal_98c_is_a_single_valueless_driver_flag() {
        let argv = ["--thermal-98c", "--lab", "--dry-run"].map(String::from);
        let parsed = Args::parse(&argv, DRIVER_OPTIONS).unwrap();
        assert_eq!(parsed.get("--thermal-98c"), Some(""));
        assert_eq!(parsed.get("--lab"), Some(""));
        for value in ["--thermal-98c", "true", "false"] {
            let invalid = ["--thermal-98c", value].map(String::from);
            assert!(Args::parse(&invalid, DRIVER_OPTIONS).is_err());
        }
    }

    #[test]
    fn lab_is_a_single_valueless_driver_flag() {
        let argv = ["--lab", "--dry-run"].map(String::from);
        let parsed = Args::parse(&argv, DRIVER_OPTIONS).unwrap();
        assert_eq!(parsed.get("--lab"), Some(""));
        assert!(parsed.get("--dry-run").is_some());
        let duplicate = ["--lab", "--lab"].map(String::from);
        assert!(Args::parse(&duplicate, DRIVER_OPTIONS).is_err());
    }
}
