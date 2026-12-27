use super::{Temp, cli, module, rejection};
use chopin_cpio::{Entry, gzip_compress, write_newc};
use std::{fs, process::Output};

// Structural fixtures only. The kernel authenticates the signature bytes.
const ALG: &[u8] = b"\x30\x05\x06\x03\x2b\x65\x70";
const SHA256: &[u8] = b"\x30\x0b\x06\x09\x60\x86\x48\x01\x65\x03\x04\x02\x01";
const MARKER: &[u8] = b"~Module signature appended~\n";
const SERIAL: &[u8] = &[0, 0xfe, 0xdc];

fn der(tag: u8, parts: &[&[u8]]) -> Vec<u8> {
    let bytes = parts.concat();
    let len = u16::try_from(bytes.len()).unwrap();
    let mut out = vec![tag];
    match len.to_be_bytes() {
        [0, n @ 0..=127] => out.push(n),
        [0, n] => out.extend([0x81, n]),
        [hi, lo] => out.extend([0x82, hi, lo]),
    }
    out.extend(bytes);
    out
}

fn seq(parts: &[&[u8]]) -> Vec<u8> {
    der(0x30, parts)
}

fn name(cn: &[u8]) -> Vec<u8> {
    let attr = seq(&[b"\x06\x03\x55\x04\x03", &der(12, &[cn])]);
    seq(&[&der(0x31, &[&attr])])
}

fn certificate(issuer: &[u8], serial: &[u8]) -> Vec<u8> {
    let ski = seq(&[b"\x06\x03\x55\x1d\x0e", &der(4, &[&der(4, &[b"key"])])]);
    let tbs = seq(&[
        b"\xa0\x03\x02\x01\x02",
        &der(2, &[serial]),
        ALG,
        &name(issuer),
        &seq(&[
            &der(0x17, &[b"240101000000Z"]),
            &der(0x18, &[b"20550101000000Z"]),
        ]),
        &name(b"issuer"), // Subject deliberately matches the expected signer issuer.
        &seq(&[ALG, &der(3, &[&[0], &[1; 32]])]),
        &der(0xa3, &[&seq(&[&ski])]),
    ]);
    seq(&[&tbs, ALG, &der(3, &[&[0], &[2; 64]])])
}

fn signer(key: Option<&[u8]>) -> Vec<u8> {
    let (version, id) = match key {
        None => (1, seq(&[&name(b"issuer"), &der(2, &[SERIAL])])),
        Some(key) => (3, der(0x80, &[key])),
    };
    seq(&[&[2, 1, version], &id, SHA256, ALG, &der(4, &[&[3; 64]])])
}

fn cms(infos: &[&[u8]]) -> Vec<u8> {
    cms_with_optional_fields(infos, &[])
}

fn cms_with_optional_fields(infos: &[&[u8]], optional: &[u8]) -> Vec<u8> {
    let data = seq(&[
        &[2, 1, 3],
        &der(0x31, &[SHA256]),
        &seq(&[b"\x06\x09\x2a\x86\x48\x86\xf7\x0d\x01\x07\x01"]),
        optional,
        &der(0x31, infos),
    ]);
    seq(&[
        b"\x06\x09\x2a\x86\x48\x86\xf7\x0d\x01\x07\x02",
        &der(0xa0, &[&data]),
    ])
}

fn signed(signature: &[u8]) -> Vec<u8> {
    let mut bytes = module("driver", "");
    bytes.extend(signature);
    bytes.extend([0, 0, 2, 0, 0, 0, 0, 0]);
    bytes.extend(u32::try_from(signature.len()).unwrap().to_be_bytes());
    bytes.extend(MARKER);
    bytes
}

fn pack(kernel: &[u8], ramdisk: &[u8], extra: &[&str]) -> Output {
    let temp = Temp::new();
    fs::write(temp.path("kernel"), kernel).unwrap();
    fs::write(temp.path("ramdisk"), ramdisk).unwrap();
    fs::write(temp.path("dtb"), b"dtb").unwrap();
    let image = temp.path("boot.img");
    let output = cli(&[
        &[
            "pack-boot",
            "--kernel",
            temp.path("kernel").to_str().unwrap(),
            "--ramdisk",
            temp.path("ramdisk").to_str().unwrap(),
            "--dtb",
            temp.path("dtb").to_str().unwrap(),
            "--output",
            image.to_str().unwrap(),
        ][..],
        extra,
    ]
    .concat());
    assert_eq!(image.exists(), output.status.success());
    output
}

fn archive(data: Vec<u8>) -> Vec<u8> {
    write_newc(&[Entry::file("lib/modules/driver.ko", data)]).unwrap()
}

#[test]
fn matches_both_identifier_forms_in_raw_and_gzipped_images() {
    let kernel = [
        b"prefix".as_slice(),
        &certificate(b"other", &[1]),
        &certificate(b"issuer", SERIAL),
        b"suffix",
    ]
    .concat();
    let ramdisk = archive(signed(&cms(&[&signer(None), &signer(Some(b"key"))])));
    let gzip = [
        gzip_compress(b"first member").unwrap(),
        gzip_compress(&kernel).unwrap(),
        b"trailing bytes".to_vec(),
    ]
    .concat();
    for result in [
        pack(&kernel, &ramdisk, &[]),
        pack(&gzip, &gzip_compress(&ramdisk).unwrap(), &[]),
    ] {
        assert!(
            result.status.success(),
            "{}",
            String::from_utf8_lossy(&result.stderr)
        );
    }
}

#[test]
fn same_issuer_different_serial_reports_all_failures_and_kernel_serials() {
    let kernel = [
        certificate(b"issuer", &[1, 0x23]),
        certificate(b"other", &[0x45]),
    ]
    .concat();
    let ramdisk = write_newc(&[
        Entry::file("first.ko", signed(&cms(&[&signer(Some(b"key"))]))),
        Entry::file("lib/modules/bad.ko", signed(&cms(&[&signer(None)]))),
        Entry::file("./inherited.ko", module("old", "")),
    ])
    .unwrap();
    let result = pack(&kernel, &gzip_compress(&ramdisk).unwrap(), &[]);
    for message in [
        "lib/modules/bad.ko",
        "serial FEDC",
        "0123, 45",
        "./inherited.ko",
        "unsigned",
    ] {
        rejection(&result, message);
    }
}

#[test]
fn same_serial_different_issuer_fails_even_if_subject_matches() {
    let result = pack(
        &certificate(b"other", SERIAL),
        &archive(signed(&cms(&[&signer(None)]))),
        &[],
    );
    rejection(&result, "issuer mismatch");
    rejection(&result, "serial FEDC");
}

#[test]
fn rejects_unmatched_second_signer_and_incomplete_certificates() {
    let mut kernel = certificate(b"issuer", SERIAL);
    let ramdisk = archive(signed(&cms(&[&signer(None), &signer(Some(b"bad"))])));
    rejection(&pack(&kernel, &ramdisk, &[]), "SKI 626164");
    kernel.pop();
    rejection(&pack(&kernel, &ramdisk, &[]), "none found");
}

#[test]
fn malformed_footer_and_pkcs7_are_fatal() {
    let kernel = certificate(b"issuer", SERIAL);
    let mut sig = cms(&[&signer(None)]);
    let mut bad_footer = signed(&sig);
    let footer = bad_footer.len() - MARKER.len() - 12;
    bad_footer[footer + 2] = 1;
    rejection(&pack(&kernel, &archive(bad_footer), &[]), "footer");
    sig.pop();
    for bad in [sig, cms(&[]), cms(&[&seq(&[&[2, 1, 1]])])] {
        rejection(&pack(&kernel, &archive(signed(&bad)), &[]), "PKCS#7");
    }
}

#[test]
fn unsigned_module_requires_explicit_opt_out_and_empty_archive_needs_no_cert() {
    let ramdisk = archive(module("driver", ""));
    rejection(&pack(b"kernel", &ramdisk, &[]), "unsigned");
    assert!(
        pack(b"kernel", &ramdisk, &["--allow-unverified-modules"])
            .status
            .success()
    );
    assert!(
        pack(b"kernel", &write_newc(&[]).unwrap(), &[])
            .status
            .success()
    );
    rejection(&pack(b"kernel", &[0x1f, 0x8b], &[]), "--ramdisk");
}

#[test]
fn module_supplied_certificate_and_malformed_kernel_der_cannot_establish_trust() {
    let cert = certificate(b"issuer", SERIAL);
    let sig = cms_with_optional_fields(&[&signer(None)], &der(0xa0, &[&cert]));
    let ramdisk = archive(signed(&sig));
    assert!(pack(&cert, &ramdisk, &[]).status.success());
    for field in [
        b"240101000000Z".as_slice(),
        &[3, 33, 0, 1],      // Subject public key BIT STRING
        &[0xa0, 3, 2, 1, 2], // Version
    ] {
        let mut broken = cert.clone();
        let offset = cert.windows(field.len()).position(|w| w == field).unwrap();
        broken[offset] = 0xff;
        rejection(&pack(&broken, &ramdisk, &[]), "none found");
    }
}
