use std::collections::{BTreeMap, BTreeSet};

use crate::{
    Module,
    audit::audit_kmi,
    depgraph::{DepGraph, DependencyIssue},
    parse_kmi_list, parse_module, parse_symvers,
    sha256::{sha256, sha256_hex},
};

const SIGNATURE: &[u8] = b"~Module signature appended~\n";

fn synthetic_elf(sections: &[(&str, u32, &[u8])]) -> Vec<u8> {
    let mut bytes = vec![0; 64];
    bytes[..7].copy_from_slice(b"\x7fELF\x02\x01\x01");
    bytes[16..18].copy_from_slice(&1u16.to_le_bytes());
    bytes[18..20].copy_from_slice(&183u16.to_le_bytes());
    bytes[20..24].copy_from_slice(&1u32.to_le_bytes());
    bytes[52..54].copy_from_slice(&64u16.to_le_bytes());
    bytes[58..60].copy_from_slice(&64u16.to_le_bytes());
    bytes[60..62].copy_from_slice(&u16::try_from(sections.len() + 2).unwrap().to_le_bytes());
    bytes[62..64].copy_from_slice(&1u16.to_le_bytes());

    let mut names = b"\0.shstrtab\0".to_vec();
    let mut headers = vec![[0; 64]];
    for &(name, kind, data) in sections {
        let name_offset = u32::try_from(names.len()).unwrap();
        names.extend(name.bytes());
        names.push(0);
        let offset = if kind == 8 {
            u64::MAX
        } else {
            bytes.len() as u64
        };
        headers.push(section_header(name_offset, kind, offset, data.len() as u64));
        if kind != 8 {
            bytes.extend_from_slice(data);
        }
    }
    headers.insert(
        1,
        section_header(1, 3, bytes.len() as u64, names.len() as u64),
    );
    bytes.extend(names);
    bytes.resize(bytes.len().next_multiple_of(8), 0);
    let table_offset = bytes.len() as u64;
    bytes[40..48].copy_from_slice(&table_offset.to_le_bytes());
    bytes.extend(headers.into_iter().flatten());
    bytes
}

fn section_header(name: u32, kind: u32, offset: u64, size: u64) -> [u8; 64] {
    let mut header = [0; 64];
    header[..4].copy_from_slice(&name.to_le_bytes());
    header[4..8].copy_from_slice(&kind.to_le_bytes());
    header[24..32].copy_from_slice(&offset.to_le_bytes());
    header[32..40].copy_from_slice(&size.to_le_bytes());
    header
}

fn version_records(versions: &[(u64, &str)]) -> Vec<u8> {
    let mut records = Vec::new();
    for &(crc, name) in versions {
        let mut record = [0; 64];
        record[..8].copy_from_slice(&crc.to_le_bytes());
        record[8..][..name.len()].copy_from_slice(name.as_bytes());
        records.extend(record);
    }
    records
}

#[test]
fn sha256_vectors_cover_one_and_two_padding_blocks() {
    for (message, expected) in [
        (
            &b""[..],
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
        ),
        (
            &b"abc"[..],
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        ),
        (
            &b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"[..],
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
        ),
    ] {
        assert_eq!(sha256_hex(message), expected);
    }
    assert_eq!(&sha256(b"abc")[..4], &[0xba, 0x78, 0x16, 0xbf]);
    assert_eq!(
        sha256_hex(&vec![b'a'; 1_000_000]),
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"
    );
}

#[test]
fn parses_symvers_and_kmi_whitespace() {
    let rows = parse_symvers("\n \t\n0x1234\tfoo\tvmlinux\tEXPORT_SYMBOL\tNS\r\n0Xff\tbar\tdrivers/bar\tEXPORT_SYMBOL_GPL\n").unwrap();
    assert_eq!(rows["foo"].crc, 0x1234);
    assert_eq!(rows["foo"].namespace, "NS");
    assert_eq!(rows["bar"].owner, "drivers/bar");
    assert_eq!(rows["bar"].namespace, "");
    assert!(
        parse_symvers("0x1\tfoo\tvmlinux\tEXPORT_SYMBOL\n0x2\tfoo\tvmlinux\tEXPORT_SYMBOL\n")
            .is_err()
    );
    assert!(parse_symvers("wrong\tcolumns").is_err());
    assert_eq!(
        parse_kmi_list("foo\n   \n bar \r\nfoo\n"),
        BTreeSet::from(["bar".into(), "foo".into()])
    );
}

#[test]
fn parses_basic_and_both_extended_version_spellings() {
    let legacy_crc = 0x1234_5678_90ab_cdef;
    let mut legacy = version_records(&[(legacy_crc, "legacy")]);
    legacy[16] = b'x';
    for (crc_name, symbol_name) in [
        ("__version_ext_crcs", "__version_ext_names"),
        ("__versions_ext_crcs", "__versions_ext_names"),
    ] {
        let mut bytes = synthetic_elf(&[
            (".modinfo", 1, b"name=test\0vermagic=6.18 SMP\0depends=first, second\0license=GPL\0firmware=a\0firmware=b\0"),
            ("__versions", 1, &legacy),
            (".bss", 8, b"not present in the file"),
            (crc_name, 1, &[1, 2, 3, 4, 5, 6, 7, 8]),
            (symbol_name, 1, b"extended_symbol\0more\0"),
        ]);
        bytes.extend(SIGNATURE);
        let module = parse_module(&bytes).unwrap();
        assert_eq!(module.module_name(), Some("test"));
        assert_eq!(module.depends(), ["first", "second"]);
        assert_eq!(module.info["firmware"], ["a", "b"]);
        assert_eq!(module.info["vermagic"], ["6.18 SMP"]);
        assert_eq!(module.info["license"], ["GPL"]);
        assert_eq!(
            module.versions,
            [
                (legacy_crc, "legacy".into()),
                (0x0403_0201, "extended_symbol".into()),
                (0x0807_0605, "more".into())
            ]
        );
        assert!(module.signed);
        bytes.push(0);
        assert!(!parse_module(&bytes).unwrap().signed);
    }
}

#[test]
fn rejects_wrong_elf_target_and_out_of_bounds_sections() {
    assert!(parse_module(b"not ELF").is_err());
    let mut bytes = synthetic_elf(&[(".modinfo", 1, b"name=example\0")]);
    bytes[18] = 0;
    assert!(parse_module(&bytes).is_err());
    bytes[18] = 183;
    bytes[5] = 2;
    assert!(parse_module(&bytes).is_err());
    let mut bytes = synthetic_elf(&[(".bad", 1, b"some data")]);
    let last = bytes.len() - 64;
    bytes[last + 24..last + 32].copy_from_slice(&u64::MAX.to_le_bytes());
    assert!(parse_module(&bytes).is_err());
}

#[test]
fn rejects_incomplete_or_mismatched_versions() {
    assert!(parse_module(&synthetic_elf(&[("__versions", 1, &[0; 63])])).is_err());
    assert!(parse_module(&synthetic_elf(&[("__versions", 1, &[1; 64])])).is_err());
    assert!(parse_module(&synthetic_elf(&[("__version_ext_crcs", 1, &[0; 4])])).is_err());
    for (crcs, names) in [
        (&[0; 3][..], &b"first\0"[..]),
        (&[0; 4][..], &b"first\0extra\0"[..]),
        (&[0; 4][..], &b"unterminated"[..]),
        (&[0; 8][..], &b"first\0\0second\0"[..]),
    ] {
        assert!(
            parse_module(&synthetic_elf(&[
                ("__version_ext_crcs", 1, crcs),
                ("__version_ext_names", 1, names)
            ]))
            .is_err()
        );
    }
}

#[test]
fn reports_required_drift_and_classifies_module_imports() {
    let reference = "1\tchanged\tvmlinux\tEXPORT_SYMBOL\n2\tmoved\tvmlinux\tEXPORT_SYMBOL\n3\tmissing\tvmlinux\tEXPORT_SYMBOL\n4\tstable\tvmlinux\tEXPORT_SYMBOL\n";
    let candidate = "9\tchanged\tvmlinux\tEXPORT_SYMBOL\n2\tmoved\tdrivers/peer\tEXPORT_SYMBOL\n4\tstable\tvmlinux\tEXPORT_SYMBOL\n5\tcore\tvmlinux\tEXPORT_SYMBOL\n6\tpeer_symbol\tdrivers/peer\tEXPORT_SYMBOL\n";
    let list = "changed\nmoved\nmissing\nstable\n";
    let records = version_records(&[
        (4, "stable"),
        (5, "core"),
        (6, "peer_symbol"),
        (7, "unknown"),
    ]);
    let module = synthetic_elf(&[("__versions", 1, &records)]);
    let report = audit_kmi(
        reference,
        list,
        candidate,
        &[("audit\".ko".into(), module.clone())],
    )
    .unwrap();
    assert_eq!((report.required, report.present), (4, 3));
    assert_eq!(report.crc_changed, BTreeSet::from(["changed".into()]));
    assert_eq!(report.provider_moved, BTreeSet::from(["moved".into()]));
    assert_eq!(report.missing, BTreeSet::from(["missing".into()]));
    assert_eq!(report.extra_core_exports, BTreeSet::from(["core".into()]));
    assert_eq!(
        report.reference_symvers_sha256,
        sha256_hex(reference.as_bytes())
    );
    assert_eq!(
        report.candidate_symvers_sha256,
        sha256_hex(candidate.as_bytes())
    );
    assert_eq!(report.kmi_list_sha256, sha256_hex(list.as_bytes()));
    let result = &report.modules["audit\".ko"];
    assert_eq!(result.sha256, sha256_hex(&module));
    assert_eq!(result.outside_kmi_core, BTreeSet::from(["core".into()]));
    assert_eq!(
        result.outside_kmi_peers["peer.ko"],
        BTreeSet::from(["peer_symbol".into()])
    );
    assert_eq!(
        result.unresolved_imports,
        BTreeSet::from(["unknown".into()])
    );
    assert!(report.to_json().contains("\"audit\\\".ko\""));
    assert!(report.to_text().contains("Missing (1): missing"));
    assert!(audit_kmi(reference, "unknown", candidate, &[]).is_err());
}

fn module(name: &str, depends: &str, imports: &[(u64, &str)]) -> Module {
    Module {
        info: BTreeMap::from([
            ("name".into(), vec![name.into()]),
            ("depends".into(), vec![depends.into()]),
        ]),
        versions: imports
            .iter()
            .map(|&(crc, symbol)| (crc, symbol.into()))
            .collect(),
        signed: false,
    }
}

#[test]
fn orders_modules_using_metadata_and_symbol_edges() {
    let exports = parse_symvers(
        "1\tpeer_symbol\tdrivers/b_peer\tEXPORT_SYMBOL\n2\tcore\tvmlinux\tEXPORT_SYMBOL\n",
    )
    .unwrap();
    let modules = BTreeMap::from([
        (
            "a.ko".into(),
            module("a", "c_alias", &[(1, "peer_symbol"), (2, "core")]),
        ),
        ("b-peer.ko".into(), module("b_peer", "", &[])),
        ("c.ko".into(), module("c_alias", "b_peer", &[])),
        ("z.ko".into(), module("z", "", &[])),
    ]);
    let graph = DepGraph::build(&modules, &exports);
    assert!(graph.issues.is_empty());
    assert_eq!(graph.cycle, None);
    assert_eq!(graph.load_order, ["b-peer.ko", "c.ko", "a.ko", "z.ko"]);
    assert_eq!(graph.modules_load(), "b-peer.ko\nc.ko\na.ko\nz.ko\n");
    assert_eq!(
        graph.modules_dep(),
        "a.ko: b-peer.ko c.ko\nb-peer.ko:\nc.ko: b-peer.ko\nz.ko:\n"
    );
    assert!(graph.to_json().contains("\"cycle\": null"));
    assert!(graph.to_markdown().contains("## Load order"));
    assert!(graph.to_dot().contains("\"a.ko\" -> \"b-peer.ko\""));
}

#[test]
fn returns_the_exact_cycle_without_blocked_ancestors() {
    let exports = parse_symvers("1\tback_edge\tdrivers/b\tEXPORT_SYMBOL\n").unwrap();
    let modules = BTreeMap::from([
        ("a.ko".into(), module("a", "b", &[])),
        ("b.ko".into(), module("b", "c", &[])),
        ("c.ko".into(), module("c", "", &[(1, "back_edge")])),
    ]);
    let graph = DepGraph::build(&modules, &exports);
    assert_eq!(
        graph.cycle,
        Some(vec!["b.ko".into(), "c.ko".into(), "b.ko".into()])
    );
    assert_eq!(graph.modules_load(), "");
    assert!(graph.to_markdown().contains("b.ko → c.ko → b.ko"));
}

#[test]
fn reports_self_dependency_as_a_cycle() {
    let exports = parse_symvers("1\tself_import\tdrivers/self\tEXPORT_SYMBOL\n").unwrap();
    let modules = BTreeMap::from([("self.ko".into(), module("self", "", &[(1, "self_import")]))]);
    let graph = DepGraph::build(&modules, &exports);
    assert_eq!(graph.cycle, Some(vec!["self.ko".into(), "self.ko".into()]));
}

#[test]
fn detects_forbidden_imports_missing_providers_and_crc_mismatches() {
    let exports = parse_symvers("1\t__symbol_get\tvmlinux\tEXPORT_SYMBOL\n2\t__symbol_put\tvmlinux\tEXPORT_SYMBOL\n3\tpeer_symbol\tdrivers/absent\tEXPORT_SYMBOL\n").unwrap();
    let modules = BTreeMap::from([(
        "a.ko".into(),
        module(
            "a",
            "missing_module",
            &[
                (5, "__symbol_get"),
                (2, "__symbol_put"),
                (3, "peer_symbol"),
                (4, "unknown"),
            ],
        ),
    )]);
    let graph = DepGraph::build(&modules, &exports);
    assert_eq!(
        graph.issues,
        BTreeSet::from([
            DependencyIssue::MissingDependency {
                module: "a.ko".into(),
                dependency: "missing_module".into()
            },
            DependencyIssue::ForbiddenImport {
                module: "a.ko".into(),
                symbol: "__symbol_get".into()
            },
            DependencyIssue::ForbiddenImport {
                module: "a.ko".into(),
                symbol: "__symbol_put".into()
            },
            DependencyIssue::MissingProvider {
                module: "a.ko".into(),
                symbol: "peer_symbol".into(),
                owner: Some("drivers/absent".into())
            },
            DependencyIssue::MissingProvider {
                module: "a.ko".into(),
                symbol: "unknown".into(),
                owner: None
            },
            DependencyIssue::CrcMismatch {
                module: "a.ko".into(),
                symbol: "__symbol_get".into(),
                expected: 1,
                actual: 5
            },
        ])
    );
}
