//! Check Linux module signer identities against X.509 certificates in the
//! assembled kernel. The kernel still verifies the signature over the payload.
//! Never use certificates supplied by the module as trust anchors.
mod der;

use self::der::Der;
use crate::Result;
use chopin_cpio::{gzip_decompress, gzip_decompress_kernel, read_newc};
use std::fmt::Write as _;

const MAGIC: &[u8] = b"~Module signature appended~\n";
const SIGNED_DATA: &[u8] = b"\x2a\x86\x48\x86\xf7\x0d\x01\x07\x02";
const DATA: &[u8] = b"\x2a\x86\x48\x86\xf7\x0d\x01\x07\x01";
const SUBJECT_KEY_ID: &[u8] = b"\x55\x1d\x0e";

pub(super) fn split_module(bytes: &[u8]) -> Option<(&[u8], &[u8])> {
    let (body, footer) = bytes.strip_suffix(MAGIC)?.split_last_chunk::<12>()?;
    // Linux PKCS#7 requires zero algo, hash, name/key lengths and padding.
    if footer[..8] != [0, 0, 2, 0, 0, 0, 0, 0] {
        return None;
    }
    let len = u32::from_be_bytes(footer[8..].try_into().ok()?) as usize;
    if len == 0 || len >= body.len() {
        return None;
    }
    Some(body.split_at(body.len() - len))
}

#[derive(PartialEq, Eq)]
struct IssuerSerial<'a> {
    issuer: &'a [u8],
    serial: &'a [u8],
}

struct Certificate<'a> {
    id: IssuerSerial<'a>,
    ski: Option<&'a [u8]>,
}

enum Signer<'a> {
    Issuer(IssuerSerial<'a>),
    KeyId(&'a [u8]),
}

impl Signer<'_> {
    fn matches(&self, cert: &Certificate) -> bool {
        match self {
            Self::Issuer(id) => *id == cert.id,
            Self::KeyId(ski) => cert.ski == Some(*ski),
        }
    }
}

fn signer_info(mut info: Der) -> Option<Signer> {
    let signer = match info.take(2)? {
        [1] => {
            let mut id = info.child(0x30)?;
            let issuer = id.name()?;
            let serial = id.serial()?;
            id.finish()?;
            Signer::Issuer(IssuerSerial { issuer, serial })
        }
        [3] => {
            let ski = info.take(0x80)?;
            ski.first()?;
            Signer::KeyId(ski)
        }
        _ => return None,
    };
    info.algorithm()?;
    if info.tag() == Some(0xa0) {
        info.take(0xa0)?; // signedAttrs
    }
    info.algorithm()?;
    info.take(4)?.first()?; // signature
    if info.tag() == Some(0xa1) {
        info.take(0xa1)?; // unsignedAttrs
    }
    info.finish()?;
    Some(signer)
}

fn signers(signature: &[u8]) -> Option<Vec<Signer<'_>>> {
    let mut content = Der(Der(signature).only(0x30)?);
    if content.oid()? != SIGNED_DATA {
        return None;
    }
    let mut data = Der(Der(content.only(0xa0)?).only(0x30)?);
    let version = data.take(2)?;
    if !matches!(version, [1 | 3 | 4 | 5]) {
        return None;
    }
    let mut digests = data.child(0x31)?;
    digests.tag()?;
    while digests.tag().is_some() {
        digests.algorithm()?;
    }
    let mut encapsulated = data.child(0x30)?;
    if encapsulated.oid()? != DATA {
        return None;
    }
    encapsulated.finish()?; // Linux module signatures are detached.
    for tag in [0xa0, 0xa1] {
        if data.tag() == Some(tag) {
            data.take(tag)?; // certificates, CRLs
        }
    }
    let mut infos = Der(data.only(0x31)?);
    let mut signers = Vec::new();
    while infos.tag().is_some() {
        let signer = signer_info(infos.child(0x30)?)?;
        if version == [1] && matches!(signer, Signer::KeyId(_)) {
            return None;
        }
        signers.push(signer);
    }
    (!signers.is_empty()).then_some(signers)
}

fn extensions<'a>(mut extensions: Der<'a>, cert: &mut Certificate<'a>) -> Option<()> {
    extensions.tag()?;
    while extensions.tag().is_some() {
        let mut ext = extensions.child(0x30)?;
        let oid = ext.oid()?;
        if ext.tag() == Some(1) && ext.take(1)? != [0xff] {
            return None;
        }
        let value = ext.only(4)?;
        if oid == SUBJECT_KEY_ID {
            let key = Der(value).only(4)?;
            key.first()?;
            if cert.ski.replace(key).is_some() {
                return None;
            }
        }
    }
    Some(())
}

fn validity(mut times: Der) -> Option<()> {
    for _ in 0..2 {
        let tag = times.tag()?;
        let digits = match tag {
            0x17 => 12, // UTCTime
            0x18 => 14, // GeneralizedTime
            _ => return None,
        };
        let value = times.take(tag)?.strip_suffix(b"Z")?;
        if value.len() != digits || !value.iter().all(u8::is_ascii_digit) {
            return None;
        }
    }
    times.finish()
}

fn certificate(input: &[u8]) -> Option<Certificate<'_>> {
    let mut outer = Der(input).child(0x30)?;
    let mut tbs = outer.child(0x30)?;
    let version = if tbs.tag() == Some(0xa0) {
        match tbs.child(0xa0)?.only(2)? {
            [v @ 1..=2] => *v,
            _ => return None,
        }
    } else {
        0 // v1 (DEFAULT)
    };
    let serial = tbs.serial()?;
    let algorithm = tbs.algorithm()?;
    if outer.algorithm()? != algorithm || !matches!(outer.only(3)?, [0, _, ..]) {
        return None;
    }
    let issuer = tbs.name()?;
    if issuer == [0x30, 0] {
        return None;
    }
    validity(tbs.child(0x30)?)?;
    tbs.name()?; // subject, not issuer
    let mut spki = tbs.child(0x30)?;
    spki.algorithm()?;
    if !matches!(spki.only(3)?, [0, _, ..]) {
        return None;
    }
    let mut cert = Certificate {
        id: IssuerSerial { issuer, serial },
        ski: None,
    };
    if version >= 1 {
        for tag in [0x81, 0x82] {
            if tbs.tag() == Some(tag) && !matches!(tbs.take(tag)?, [0..=7, _, ..]) {
                return None;
            }
        }
    }
    if version == 2 && tbs.tag() == Some(0xa3) {
        extensions(Der(tbs.child(0xa3)?.only(0x30)?), &mut cert)?;
    }
    tbs.finish()?;
    Some(cert)
}

fn certificates(image: &[u8]) -> Vec<Certificate<'_>> {
    image
        .iter()
        .enumerate()
        .filter(|&(_, &byte)| byte == 0x30)
        .filter_map(|(offset, _)| certificate(&image[offset..]))
        .collect()
}

fn hex(bytes: &[u8]) -> String {
    let mut result = String::new();
    for byte in bytes {
        write!(result, "{byte:02X}").unwrap();
    }
    result
}

fn check_module(bytes: &[u8], certs: &[Certificate]) -> Result {
    if !bytes.ends_with(MAGIC) {
        return Err("unsigned or truncated module (missing signature marker)".into());
    }
    let (_, signature) = split_module(bytes).ok_or("malformed module signature footer")?;
    for signer in signers(signature).ok_or("malformed PKCS#7 module signature")? {
        if !certs.iter().any(|cert| signer.matches(cert)) {
            let id = match signer {
                Signer::Issuer(id) if certs.iter().any(|cert| cert.id.serial == id.serial) => {
                    format!("serial {} (issuer mismatch)", hex(id.serial))
                }
                Signer::Issuer(id) => format!("serial {}", hex(id.serial)),
                Signer::KeyId(key) => format!("SKI {}", hex(key)),
            };
            return Err(format!("no matching --kernel certificate for signer {id}"));
        }
    }
    Ok(())
}

pub(super) fn verify(kernel: &[u8], ramdisk: &[u8]) -> Result {
    let archive;
    let bytes = if ramdisk.starts_with(&[0x1f, 0x8b]) {
        archive = gzip_decompress(ramdisk).map_err(|e| format!("--ramdisk: {e}"))?;
        &archive[..]
    } else {
        ramdisk
    };
    let entries = read_newc(bytes).map_err(|e| format!("--ramdisk: {e}"))?;
    let mut modules = entries
        .iter()
        .filter(|entry| entry.name.as_bytes().ends_with(b".ko"))
        .peekable();
    if modules.peek().is_none() {
        return Ok(());
    }
    let decompressed;
    let image = if kernel.starts_with(&[0x1f, 0x8b]) {
        decompressed = gzip_decompress_kernel(kernel).map_err(|e| format!("--kernel: {e}"))?;
        &decompressed[..]
    } else {
        kernel
    };
    let certs = certificates(image);
    let mut errors = Vec::new();
    for entry in modules {
        if let Err(error) = check_module(&entry.data, &certs) {
            errors.push(format!("{}: {error}", entry.name));
        }
    }
    if errors.is_empty() {
        return Ok(());
    }
    let serials = if certs.is_empty() {
        "none found".to_owned()
    } else {
        certs
            .iter()
            .map(|cert| hex(cert.id.serial))
            .collect::<Vec<_>>()
            .join(", ")
    };
    Err(format!(
        "module signer verification failed (--kernel X.509 serials: {serials})\n{}",
        errors.join("\n")
    ))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn footer_requires_pkcs7_zero_reserved_fields_and_nonempty_payload() {
        let mut bytes = b"xy".to_vec();
        bytes.extend([0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 1]);
        bytes.extend(MAGIC);
        assert_eq!(split_module(&bytes), Some((&b"x"[..], &b"y"[..])));
        for index in 2..10 {
            bytes[index] ^= 1;
            assert!(split_module(&bytes).is_none());
            bytes[index] ^= 1;
        }
        for length in [0, 2, 3, u32::MAX] {
            bytes[10..14].copy_from_slice(&length.to_be_bytes());
            assert!(split_module(&bytes).is_none());
        }
        assert!(split_module(MAGIC).is_none());
    }
}
