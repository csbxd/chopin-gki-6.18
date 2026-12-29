//! Chopin boot image and device-tree kernel argument policy.
use std::collections::BTreeSet;

pub const RETAIL_DEFAULT_CMDLINE: &str = "bootopt=64S3,32N2,64N2 androidboot.serialconsole=0";

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[allow(clippy::struct_excessive_bools)] // Four independent Cargo features.
pub struct CmdlinePolicy {
    pub allow_panic: bool,
    pub allow_kmsg: bool,
    pub allow_ignore_unused: bool,
    pub allow_s2idle: bool,
}

impl CmdlinePolicy {
    #[must_use]
    pub const fn retail() -> Self {
        Self {
            allow_panic: false,
            allow_kmsg: false,
            allow_ignore_unused: false,
            allow_s2idle: false,
        }
    }

    #[must_use]
    pub const fn compiled() -> Self {
        Self {
            allow_panic: cfg!(feature = "debug-panic"),
            allow_kmsg: cfg!(feature = "debug-kmsg"),
            allow_ignore_unused: cfg!(feature = "bringup-ignore-unused"),
            allow_s2idle: cfg!(feature = "bringup-s2idle"),
        }
    }

    fn violation(self, key: &str, value: Option<&str>) -> Option<String> {
        let feature = match (key, value) {
            ("pd_ignore_unused" | "clk_ignore_unused" | "regulator_ignore_unused", _)
                if !self.allow_ignore_unused => "bringup-ignore-unused",
            ("mem_sleep_default", Some("s2idle")) if !self.allow_s2idle => "bringup-s2idle",
            ("panic", _) if !self.allow_panic => "debug-panic",
            ("printk.devkmsg", Some("on")) if !self.allow_kmsg => "debug-kmsg",
            ("printk.devkmsg", Some("off")) => return Some(
                "printk.devkmsg=off blocks Android bpfloader access to /dev/kmsg".into(),
            ),
            ("slub_debug" | "page_owner", _) => return Some(format!(
                "fix DTB /chosen/bootargs instead of overriding {key}"
            )),
            ("kvm-arm.mode", _) => return Some(
                "configure kvm-arm.mode in GKI CONFIG_CMDLINE instead of overriding in boot.img/DTB".into(),
            ),
            ("root", Some("/dev/ram")) | ("loop.max_part" | "loop.max-part", Some("7")) => return Some(
                "duplicate argument: MT6893 LK already appends root=/dev/ram and loop.max_part=7".into(),
            ),
            _ => return None,
        };
        Some(format!(
            "requires --features {feature} or --features debug-cmdline"
        ))
    }

    /// Check both sources together, stopping at each source's init argument separator.
    ///
    /// # Errors
    /// Reports all forbidden and duplicate kernel arguments, including their source.
    pub fn validate_boot_cmdline(
        &self,
        boot_cmdline: &str,
        chosen_bootargs: Option<&str>,
    ) -> Result<(), Vec<String>> {
        let mut errors = Vec::new();
        let mut tokens = BTreeSet::new();
        let mut keys = BTreeSet::new();
        for (source, line) in [
            ("DTB /chosen/bootargs", chosen_bootargs.unwrap_or_default()),
            ("boot.img", boot_cmdline),
        ] {
            for token in arguments(line) {
                if is_separator(token) {
                    break;
                }
                if token.matches('"').count() % 2 != 0 {
                    errors.push(format!("{source}: unterminated quote in {token}"));
                    break;
                }
                let arg = token.trim_matches('"');
                let (key, value) = arg
                    .split_once('=')
                    .map_or((arg, None), |(k, v)| (k, Some(v.trim_matches('"'))));
                if let Some(reason) = self.violation(key, value) {
                    errors.push(format!("{source}: {token}: {reason}"));
                }
                if !tokens.insert((key, value)) {
                    errors.push(format!("{source}: duplicate argument {token}"));
                } else if key != "console" && !keys.insert(key) {
                    errors.push(format!("{source}: duplicate singleton key {key} ({token})"));
                }
            }
        }
        if errors.is_empty() {
            Ok(())
        } else {
            Err(errors)
        }
    }
}

// Retain quotes and whitespace inside values when rebuilding the command line.
fn arguments(line: &str) -> impl Iterator<Item = &str> {
    let mut quoted = false;
    line.split(move |c: char| {
        if c == '"' {
            quoted = !quoted;
        }
        !quoted && (c.is_ascii_whitespace() || c == '\x0b')
    })
    .filter(|arg| !arg.is_empty())
}

fn is_separator(token: &str) -> bool {
    token == "--" || token == r#""--""#
}

/// Insert additional kernel parameters before any init arguments.
#[must_use]
pub fn compose_cmdline(base: &str, extras: &[String]) -> String {
    let mut args = arguments(base).collect::<Vec<_>>();
    let index = args
        .iter()
        .position(|arg| is_separator(arg))
        .unwrap_or(args.len());
    args.splice(
        index..index,
        extras.iter().flat_map(|extra| arguments(extra)),
    );
    args.join(" ")
}

fn word(bytes: &mut &[u8]) -> Result<usize, String> {
    let (value, rest) = bytes.split_first_chunk::<4>().ok_or("truncated FDT word")?;
    *bytes = rest;
    Ok(u32::from_be_bytes(*value) as usize)
}

fn padded<'a>(bytes: &mut &'a [u8], len: usize) -> Result<&'a [u8], String> {
    let size = len
        .checked_next_multiple_of(4)
        .ok_or("FDT length overflow")?;
    let (data, rest) = bytes.split_at_checked(size).ok_or("truncated FDT data")?;
    *bytes = rest;
    Ok(&data[..len])
}

fn name(bytes: &[u8]) -> Result<&str, String> {
    let end = bytes
        .iter()
        .position(|&b| b == 0)
        .ok_or("unterminated FDT name")?;
    std::str::from_utf8(&bytes[..end]).map_err(|_| "invalid FDT name".into())
}

fn fdt_blocks(dtb: &[u8]) -> Result<(&[u8], &[u8]), String> {
    let mut header = dtb.get(4..40).ok_or("truncated FDT header")?;
    let total = word(&mut header)?;
    let structure = word(&mut header)?;
    let strings = word(&mut header)?;
    let reserve = word(&mut header)?;
    let version = word(&mut header)?;
    let compatible = word(&mut header)?;
    let _boot_cpu = word(&mut header)?;
    let strings_len = word(&mut header)?;
    let structure_len = word(&mut header)?;
    if version < 17 || compatible > 17 {
        return Err("unsupported FDT header version".into());
    }
    let blob = dtb.get(..total).ok_or("truncated FDT blob")?;
    let invalid = "invalid FDT block bounds";
    let reservations = blob.get(reserve..structure).ok_or(invalid)?;
    if reserve < 40
        || !reserve.is_multiple_of(8)
        || !structure.is_multiple_of(4)
        || !reservations.as_chunks::<16>().0.contains(&[0; 16])
    {
        return Err("invalid FDT reservation map or alignment".into());
    }
    let data = blob
        .get(structure..strings)
        .and_then(|s| s.get(..structure_len))
        .ok_or(invalid)?;
    let names = blob
        .get(strings..)
        .and_then(|s| s.get(..strings_len))
        .ok_or(invalid)?;
    Ok((data, names))
}

/// Read the final tree's `/chosen/bootargs`. Non-FDT fixtures have no bootargs.
///
/// # Errors
/// Rejects malformed FDT headers, structures, names and bootargs strings.
pub fn extract_chosen_bootargs(dtb: &[u8]) -> Result<Option<String>, String> {
    const FDT_BEGIN_NODE: usize = 1;
    const FDT_END_NODE: usize = 2;
    const FDT_PROP: usize = 3;
    const FDT_NOP: usize = 4;
    const FDT_END: usize = 9;

    if !dtb.starts_with(&0xd00d_feed_u32.to_be_bytes()) {
        return Ok(None);
    }
    let (mut data, names) = fdt_blocks(dtb)?;
    let mut depth = 0_usize;
    let mut seen_root = false;
    let mut seen_chosen = false;
    let mut in_chosen = false;
    let mut properties_allowed = false;
    let mut bootargs = None;
    loop {
        match word(&mut data)? {
            FDT_BEGIN_NODE => {
                let node = name(data)?;
                padded(&mut data, node.len() + 1)?;
                if depth == 0 {
                    if seen_root || !node.is_empty() {
                        return Err("invalid FDT root".into());
                    }
                    seen_root = true;
                } else if node.is_empty() {
                    return Err("empty FDT child name".into());
                }
                depth += 1;
                if depth == 2 {
                    in_chosen = node == "chosen";
                    if in_chosen && seen_chosen {
                        return Err("duplicate FDT /chosen".into());
                    }
                    seen_chosen |= in_chosen;
                }
                properties_allowed = true;
            }
            FDT_END_NODE if depth > 0 => {
                depth -= 1;
                properties_allowed = false;
            }
            FDT_PROP if properties_allowed => {
                let len = word(&mut data)?;
                let offset = word(&mut data)?;
                let property = name(names.get(offset..).ok_or("invalid FDT name offset")?)?;
                if property.is_empty() {
                    return Err("empty FDT property name".into());
                }
                let value = padded(&mut data, len)?;
                if depth == 2 && in_chosen && property == "bootargs" {
                    if bootargs.is_some() || !value.ends_with(&[0]) {
                        return Err("duplicate or unterminated FDT /chosen/bootargs".into());
                    }
                    let line = std::str::from_utf8(value)
                        .map_err(|_| "invalid UTF-8 in FDT /chosen/bootargs")?
                        .trim_end_matches('\0');
                    if line.contains('\0') {
                        return Err("embedded NUL in FDT /chosen/bootargs".into());
                    }
                    bootargs = Some(line.to_owned());
                }
            }
            FDT_NOP => {}
            FDT_END if seen_root && depth == 0 && data.is_empty() => return Ok(bootargs),
            token => return Err(format!("unexpected FDT token {token} at depth {depth}")),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const CLEAN: &str = "console=tty0 console=ttyS0,921600n1 vmalloc=400M swiotlb=noforce firmware_class.path=/vendor/firmware";
    const ALWAYS_FORBIDDEN: &[&str] = &[
        "printk.devkmsg=off",
        r#"printk.devkmsg="off""#,
        r#""printk.devkmsg=off""#,
        "slub_debug",
        "slub_debug=-",
        "slub_debug=OFZPU",
        "page_owner",
        "page_owner=off",
        "page_owner=on",
        "kvm-arm.mode",
        "kvm-arm.mode=nvhe",
        "root=/dev/ram",
        "loop.max-part=7",
        "loop.max_part=7",
        "console=tty0 console=tty0",
        "quiet quiet",
        "bootopt=a bootopt=b",
    ];

    fn check_both(policy: CmdlinePolicy, line: &str, expected: Option<&str>) {
        for result in [
            policy.validate_boot_cmdline(line, None),
            policy.validate_boot_cmdline("", Some(line)),
        ] {
            if let Some(reason) = expected {
                let errors = result.unwrap_err();
                assert!(
                    errors.iter().any(|e| e.contains(reason)),
                    "{line}: {errors:?}"
                );
            } else {
                assert_eq!(result, Ok(()), "{line}");
            }
        }
    }

    #[test]
    fn features_only_relax_their_own_rules() {
        let retail = CmdlinePolicy::retail();
        assert_eq!(retail, CmdlinePolicy::default());
        let categories: &[(&str, CmdlinePolicy, &[&str])] = &[
            (
                "debug-panic",
                CmdlinePolicy {
                    allow_panic: true,
                    ..retail
                },
                &["panic", "panic=4", "panic=-1", "panic=", "panic=0"],
            ),
            (
                "debug-kmsg",
                CmdlinePolicy {
                    allow_kmsg: true,
                    ..retail
                },
                &["printk.devkmsg=on", r#"printk.devkmsg="on""#],
            ),
            (
                "bringup-ignore-unused",
                CmdlinePolicy {
                    allow_ignore_unused: true,
                    ..retail
                },
                &[
                    "pd_ignore_unused",
                    "clk_ignore_unused",
                    "regulator_ignore_unused",
                ],
            ),
            (
                "bringup-s2idle",
                CmdlinePolicy {
                    allow_s2idle: true,
                    ..retail
                },
                &["mem_sleep_default=s2idle"],
            ),
        ];
        let debug = CmdlinePolicy {
            allow_panic: true,
            allow_kmsg: true,
            allow_ignore_unused: true,
            allow_s2idle: true,
        };
        for policy in [retail, debug, CmdlinePolicy::compiled()]
            .into_iter()
            .chain(categories.iter().map(|c| c.1))
        {
            for line in ALWAYS_FORBIDDEN {
                check_both(
                    policy,
                    line,
                    Some(line.split_ascii_whitespace().next_back().unwrap()),
                );
            }
        }
        for &(feature, enabled, lines) in categories {
            let reason = format!("--features {feature}");
            for line in lines {
                check_both(retail, line, Some(&reason));
                check_both(debug, line, None);
                for &(_, policy, _) in categories {
                    check_both(policy, line, (policy != enabled).then_some(&reason));
                }
            }
        }
    }

    #[test]
    fn checks_duplicates_within_and_across_sources() {
        let policy = CmdlinePolicy::retail();
        policy
            .validate_boot_cmdline(RETAIL_DEFAULT_CMDLINE, Some(CLEAN))
            .unwrap();
        for key in [
            "loglevel",
            "panic",
            "printk.devkmsg",
            "mem_sleep_default",
            "bootopt",
            "androidboot.serialconsole",
            "root",
            "loop.max_part",
            "vmalloc",
            "swiotlb",
            "firmware_class.path",
            "unknown",
        ] {
            let first = format!("{key}=1");
            let second = format!("{key}=2");
            check_both(
                policy,
                &format!("{first} {second}"),
                Some("duplicate singleton"),
            );
            let errors = policy
                .validate_boot_cmdline(&first, Some(&second))
                .unwrap_err();
            assert!(
                errors.iter().any(|e| e.contains("duplicate singleton")),
                "{key}"
            );
        }
        for token in ["quiet", "console=tty0", "loglevel=3"] {
            let errors = policy
                .validate_boot_cmdline(token, Some(token))
                .unwrap_err();
            assert!(errors[0].contains("duplicate argument"));
        }
        check_both(
            policy,
            r#"console=tty0 console="tty0""#,
            Some("duplicate argument"),
        );
    }

    #[test]
    fn quotes_and_init_arguments() {
        let line = compose_cmdline(
            "  foo=\"a  b panic=4\"\tquiet   --   printk.devkmsg=off   quiet ",
            &["  loglevel=3   mem_sleep_default=deep ".into()],
        );
        assert_eq!(
            line,
            r#"foo="a  b panic=4" quiet loglevel=3 mem_sleep_default=deep -- printk.devkmsg=off quiet"#
        );
        let policy = CmdlinePolicy::retail();
        check_both(policy, &line, None);
        check_both(policy, "foo=\"unterminated panic=4", Some("unterminated"));
        assert!(
            policy
                .validate_boot_cmdline("panic=4", Some("quiet -- init"))
                .is_err()
        );
    }

    // FDT v17 with an empty reservation map, a NOP and /chosen/bootargs.
    fn tree() -> Vec<u8> {
        let words = [
            0xd00d_feed_u32,
            117,
            56,
            108,
            40,
            17,
            16,
            0,
            9,
            52,
            0,
            0,
            0,
            0,
            1,
            0,
            4,
            1,
            u32::from_be_bytes(*b"chos"),
            u32::from_be_bytes(*b"en\0\0"),
            3,
            4,
            0,
            u32::from_be_bytes(*b"ok\0\0"),
            2,
            2,
            9,
        ];
        let mut dtb = words
            .into_iter()
            .flat_map(u32::to_be_bytes)
            .collect::<Vec<_>>();
        dtb.extend(b"bootargs\0");
        dtb
    }

    #[test]
    fn reads_only_chosen_bootargs() {
        assert_eq!(extract_chosen_bootargs(b"dtb"), Ok(None));
        assert_eq!(extract_chosen_bootargs(b"synthetic"), Ok(None));
        let mut dtb = tree();
        assert_eq!(extract_chosen_bootargs(&dtb), Ok(Some("ok".into())));
        dtb[108] = b'x';
        assert_eq!(extract_chosen_bootargs(&dtb), Ok(None));
        dtb[108] = b'b';
        dtb[72] = b'x';
        assert_eq!(extract_chosen_bootargs(&dtb), Ok(None));
    }

    #[test]
    fn rejects_truncation_and_invalid_fdt_even_after_bootargs() {
        let dtb = tree();
        for len in 4..dtb.len() {
            assert!(extract_chosen_bootargs(&dtb[..len]).is_err(), "{len}");
        }
        for (offset, value) in [
            (4, 116),
            (8, 57),
            (12, 100),
            (16, 0),
            (32, 8),
            (36, 48),
            (56, 2),
            (64, 99),
            (84, u32::MAX),
            (88, 8),
            (88, 9),
            (92, u32::MAX),
            (92, u32::from_be_bytes(*b"a\0b\0")),
            (100, 4),
            (104, 1),
        ] {
            let mut bad = dtb.clone();
            bad[offset..offset + 4].copy_from_slice(&value.to_be_bytes());
            assert!(extract_chosen_bootargs(&bad).is_err(), "{offset}");
        }
    }
}
