use std::collections::BTreeMap;

use crate::{
    Entry, gzip_compress, gzip_decompress, ramdisk::pack_modules_ramdisk, read_newc, write_newc,
};

#[test]
fn round_trip_preserves_metadata_and_exact_header_offsets() {
    let mut device = Entry::file("dev/test", vec![1, 2, 3, 4, 5]);
    device.mode = 0o020_660;
    device.uid = 11;
    device.gid = 22;
    device.nlink = 3;
    device.mtime = 0xfade_deed;
    device.devmajor = 33;
    device.devminor = 44;
    device.rdevmajor = 55;
    device.rdevminor = 66;
    let entries = [
        device,
        Entry::directory("dir"),
        Entry::file("dir/file", vec![7, 8]),
    ];
    let archive = write_newc(&entries).unwrap();
    assert_eq!(
        &archive[..110],
        concat!(
            "070701", "00000001", "000021b0", "0000000b", "00000016", "00000003", "fadedeed",
            "00000005", "00000021", "0000002c", "00000037", "00000042", "00000009", "00000000"
        )
        .as_bytes()
    );
    assert_eq!(
        &archive[110..128],
        b"dev/test\0\0\x01\x02\x03\x04\x05\0\0\0"
    );
    assert_eq!(
        archive
            .windows(b"TRAILER!!!".len())
            .filter(|window| *window == b"TRAILER!!!")
            .count(),
        1
    );
    let mut padded = archive;
    padded.extend([0; 512]);
    assert_eq!(read_newc(&padded).unwrap(), entries);
    *padded.last_mut().unwrap() = 1;
    assert!(read_newc(&padded).is_err());
}

#[test]
fn handles_empty_archives_and_rejects_duplicates_and_invalid_names() {
    let empty = write_newc(&[]).unwrap();
    assert_eq!(read_newc(&empty).unwrap(), []);
    assert!(read_newc(b"").is_err());
    for invalid in ["", "embedded\0nul", "TRAILER!!!"] {
        assert!(write_newc(&[Entry::file(invalid, Vec::new())]).is_err());
    }
    let one = Entry::file("one", Vec::new());
    assert!(write_newc(&[one.clone(), one.clone()]).is_err());
    let mut archive = write_newc(&[one, Entry::file("two", Vec::new())]).unwrap();
    archive[226..229].copy_from_slice(b"one");
    assert!(
        read_newc(&archive)
            .unwrap_err()
            .contains("duplicate CPIO entry: one")
    );
}

#[test]
fn rejects_truncated_records_and_invalid_hexadecimal_fields() {
    let archive = write_newc(&[Entry::file("file", vec![0; 9])]).unwrap();
    for length in [5, 109, 113, 120, 126, archive.len() - 1] {
        assert!(read_newc(&archive[..length]).is_err());
    }
    let mut invalid = archive;
    invalid[54] = b'+';
    assert!(read_newc(&invalid).is_err());
}

#[test]
fn gzip_cpio_round_trip_exceeds_pipe_capacity_in_both_directions() {
    let mut state = 0x1234_5678u32;
    let payload: Vec<_> = (0..300_000)
        .map(|_| {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            state.to_le_bytes()[0]
        })
        .collect();
    let entries = [Entry::file("payload", payload)];
    let raw = write_newc(&entries).unwrap();
    let compressed = gzip_compress(&raw).unwrap();
    assert!(compressed.len() > 65_536);
    assert_eq!(
        read_newc(&gzip_decompress(&compressed).unwrap()).unwrap(),
        entries
    );
    assert!(
        gzip_decompress(b"not gzip")
            .unwrap_err()
            .contains("gzip failed")
    );
}

#[test]
fn merges_ramdisk_modules_metadata_and_nested_firmware() {
    let init = Entry::file("init", vec![1, 2]);
    let unrelated = Entry::file("lib/existing", vec![3]);
    let mut lib = Entry::directory("./lib/");
    lib.uid = 42;
    let base = gzip_compress(
        &write_newc(&[
            init.clone(),
            lib,
            Entry::file("lib/modules", Vec::new()),
            Entry::file("./lib/modules/a.ko", vec![0]),
            Entry::file("lib/modules/modules.load", vec![0]),
            Entry::file("lib/firmware/old.bin", vec![9]),
            unrelated.clone(),
        ])
        .unwrap(),
    )
    .unwrap();
    let packed = pack_modules_ramdisk(
        &base,
        &[
            ("a.ko".into(), vec![5]),
            ("lib/modules/b.ko".into(), vec![6]),
        ],
        &["b.ko".into(), "a.ko".into()],
        "b.ko:\na.ko: b.ko\n",
        &[
            ("vendor/sub/device.bin".into(), vec![7]),
            ("old.bin".into(), vec![8]),
        ],
    )
    .unwrap();
    let entries = read_newc(&gzip_decompress(&packed).unwrap()).unwrap();
    let paths: Vec<_> = entries.iter().map(|entry| entry.name.as_str()).collect();
    for (parent, child) in [
        ("lib", "lib/modules"),
        ("lib/modules", "lib/modules/a.ko"),
        (
            "lib/firmware/vendor/sub",
            "lib/firmware/vendor/sub/device.bin",
        ),
    ] {
        assert!(
            paths.iter().position(|path| *path == parent).unwrap()
                < paths.iter().position(|path| *path == child).unwrap()
        );
    }
    let files: BTreeMap<_, _> = entries
        .iter()
        .map(|entry| (entry.name.as_str(), entry))
        .collect();
    assert_eq!(files["init"], &init);
    assert_eq!(files["lib/existing"], &unrelated);
    assert_eq!(files["lib"].uid, 42);
    assert_eq!(files["lib/modules"].mode, 0o040_755);
    assert_eq!(files["lib/modules/a.ko"].data, [5]);
    assert_eq!(files["lib/modules/b.ko"].data, [6]);
    assert_eq!(files["lib/modules/modules.load"].data, b"b.ko\na.ko\n");
    assert_eq!(
        files["lib/modules/modules.dep"].data,
        b"b.ko:\na.ko: b.ko\n"
    );
    for kind in ["alias", "softdep", "options", "blocklist"] {
        assert_eq!(
            files[format!("lib/modules/modules.{kind}").as_str()].data,
            []
        );
    }
    assert_eq!(files["lib/firmware/old.bin"].data, [8]);
    assert_eq!(files["lib/firmware/vendor/sub/device.bin"].data, [7]);
}

#[test]
fn creates_missing_directories_and_rejects_install_path_collisions() {
    let base = gzip_compress(&write_newc(&[]).unwrap()).unwrap();
    let packed = pack_modules_ramdisk(&base, &[], &[], "", &[]).unwrap();
    let archive = read_newc(&gzip_decompress(&packed).unwrap()).unwrap();
    assert_eq!(
        &archive[..3],
        &[
            Entry::directory("lib"),
            Entry::directory("lib/firmware"),
            Entry::directory("lib/modules")
        ]
    );
    let modules = [
        ("same.ko".into(), vec![]),
        ("lib/modules/same.ko".into(), vec![]),
    ];
    assert!(pack_modules_ramdisk(&base, &modules, &[], "", &[]).is_err());
    let firmware = [
        ("vendor".into(), vec![]),
        ("vendor/image.bin".into(), vec![]),
    ];
    assert!(pack_modules_ramdisk(&base, &[], &[], "", &firmware).is_err());
    assert!(pack_modules_ramdisk(&base, &[], &[], "", &[("../escape".into(), vec![])]).is_err());
}

#[test]
fn only_kernel_gzip_accepts_appended_data_and_still_rejects_corruption() {
    let mut bytes = gzip_compress(b"Image").unwrap();
    bytes.extend(gzip_compress(b" part two").unwrap());
    let end = bytes.len();
    bytes.extend(b"appended DTB");
    assert_eq!(
        crate::gzip_decompress_kernel(&bytes).unwrap(),
        b"Image part two"
    );
    assert!(gzip_decompress(&bytes).is_err());
    assert!(crate::gzip_decompress_kernel(&bytes[..end - 1]).is_err());
    bytes[end - 8] ^= 1; // CRC of second member
    assert!(crate::gzip_decompress_kernel(&bytes).is_err());
}

#[test]
fn recovery_list_replaces_only_its_own_policy() {
    use crate::ramdisk::pack_checked_boot_ramdisk;
    let base = gzip_compress(
        &write_newc(&[
            Entry::file(
                "./lib/modules/modules.load.recovery",
                b"stale.ko\n".to_vec(),
            ),
            Entry::file("lib/modules/modules.load.charger", b"core.ko\n".to_vec()),
        ])
        .unwrap(),
    )
    .unwrap();
    let modules = [
        ("core.ko".to_owned(), vec![1]),
        ("audio.ko".to_owned(), vec![2]),
    ];
    let normal = ["core.ko".to_owned(), "audio.ko".to_owned()];
    let pack = |order: Option<&[String]>| {
        pack_checked_boot_ramdisk(
            &base,
            &modules,
            &normal,
            order.map(|order| crate::ramdisk::Recovery {
                order,
                guard: None,
                policy: None,
            }),
            "core.ko:\naudio.ko: core.ko\n",
            &[],
            |_| Ok(()),
        )
    };
    let data = pack(Some(&normal[..1])).unwrap();
    let files = read_newc(&gzip_decompress(&data).unwrap()).unwrap();
    assert_eq!(
        files
            .iter()
            .filter(|e| e.name.ends_with("modules.load.recovery"))
            .count(),
        1
    );
    let contents = |name| &files.iter().find(|e| e.name == name).unwrap().data;
    assert_eq!(contents("lib/modules/modules.load.recovery"), b"core.ko\n");
    assert_eq!(contents("lib/modules/modules.load"), b"core.ko\naudio.ko\n");
    assert_eq!(contents("lib/modules/modules.load.charger"), b"core.ko\n");
    assert_eq!(contents("lib/modules/audio.ko"), &[2]);
    let old = read_newc(&gzip_decompress(&pack(None).unwrap()).unwrap()).unwrap();
    assert!(
        old.iter()
            .any(|e| e.name.ends_with("modules.load.recovery") && e.data == b"stale.ko\n")
    );
    for invalid in [
        vec![],
        vec!["missing.ko".to_owned()],
        vec!["core.ko".to_owned(); 2],
    ] {
        assert!(pack(Some(&invalid)).is_err());
    }
}

#[test]
fn guarded_service_keeps_recovery_domain_socket_and_stock_executable() {
    use crate::ramdisk::{Recovery, pack_checked_boot_ramdisk};
    let init = "system/etc/init/hw/init.rc";
    let service = "service recovery /system/bin/recovery\n    socket recovery stream 422 system system\n    seclabel u:r:recovery:s0\n";
    let mut guard = [0; 120];
    guard[..6].copy_from_slice(b"\x7fELF\x02\x01");
    guard[16] = 3;
    guard[18] = 183;
    guard[32] = 64;
    guard[54] = 56;
    guard[56] = 1;
    guard[64] = 1;
    guard[68] = 5;
    let policy = b"\x8c\xff\x7c\xf9\x08\0\0\0SE Linux\x1e\0\0\0policy";
    let pack = |rc: &str, bytes: &[u8]| {
        let base = gzip_compress(
            &write_newc(&[
                Entry::file(init, rc.as_bytes().to_vec()),
                Entry::file("sepolicy", policy[..20].to_vec()),
                Entry::file("system/bin/recovery", vec![12]),
            ])
            .unwrap(),
        )
        .unwrap();
        let order = ["a.ko".to_owned()];
        pack_checked_boot_ramdisk(
            &base,
            &[("a.ko".to_owned(), vec![1])],
            &order,
            Some(Recovery {
                order: &order,
                guard: Some(bytes),
                policy: Some(policy),
            }),
            "a.ko:\n",
            &[],
            |_| Ok(()),
        )
    };
    let packed = pack(service, &guard).unwrap();
    let files = read_newc(&gzip_decompress(&packed).unwrap()).unwrap();
    let find = |path| files.iter().find(|e| e.name == path).unwrap();
    assert_eq!(
        find(init).data,
        service
            .replace("/system/bin/recovery", "/system/bin/chopin-recovery-guard")
            .as_bytes()
    );
    assert_eq!(find("system/bin/recovery").data, [12]);
    assert_eq!(find("sepolicy").data, policy);
    assert_eq!(find("system/bin/chopin-recovery-guard").mode, 0o100_755);
    assert!(pack(service, &[]).is_err());
    let mut dynamic = guard;
    dynamic[64] = 3;
    assert!(pack(service, &dynamic).is_err());
    assert!(pack(&service.repeat(2), &guard).is_err());
    assert!(pack("service recovery /system/bin/recovery --sideload\n", &guard).is_err());
}
