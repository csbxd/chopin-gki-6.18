//! Parsers for kernel export tables and raw KMI symbol lists.

use std::collections::{BTreeMap, BTreeSet};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Symvers {
    pub crc: u64,
    pub symbol: String,
    pub owner: String,
    pub export: String,
    pub namespace: String,
}

pub type SymbolTable = BTreeMap<String, Symvers>;

/// Parse the tab-delimited output of `modpost`.
///
/// # Errors
/// Returns an error for malformed rows or duplicate symbols.
pub fn parse_symvers(text: &str) -> Result<SymbolTable, String> {
    let mut symbols = BTreeMap::new();
    for (index, line) in text.lines().enumerate() {
        if line.trim().is_empty() {
            continue;
        }
        let line_number = index + 1;
        let mut fields = line.split('\t');
        let (Some(crc), Some(symbol), Some(owner), Some(export)) =
            (fields.next(), fields.next(), fields.next(), fields.next())
        else {
            return Err(format!(
                "line {line_number}: expected 4 or 5 tab-separated fields"
            ));
        };
        let namespace = fields.next().unwrap_or_default();
        if fields.next().is_some() || [symbol, owner, export].iter().any(|field| field.is_empty()) {
            return Err(format!("line {line_number}: invalid symbol record"));
        }
        let crc = crc
            .strip_prefix("0x")
            .or_else(|| crc.strip_prefix("0X"))
            .unwrap_or(crc);
        let crc = u64::from_str_radix(crc, 16)
            .map_err(|error| format!("line {line_number}: invalid CRC: {error}"))?;
        let entry = Symvers {
            crc,
            symbol: symbol.into(),
            owner: owner.into(),
            export: export.into(),
            namespace: namespace.into(),
        };
        if symbols.insert(symbol.into(), entry).is_some() {
            return Err(format!("line {line_number}: duplicate symbol {symbol}"));
        }
    }
    Ok(symbols)
}

/// Parse one required symbol per non-blank line.
#[must_use]
pub fn parse_kmi_list(text: &str) -> BTreeSet<String> {
    text.lines()
        .map(str::trim)
        .filter(|line| !line.is_empty())
        .map(str::to_owned)
        .collect()
}

pub(crate) fn module_key(name: &str) -> String {
    let basename = name.rsplit('/').next().unwrap_or(name);
    basename
        .strip_suffix(".ko")
        .unwrap_or(basename)
        .replace('-', "_")
}

pub(crate) fn provider_file(owner: &str) -> String {
    let basename = owner.rsplit('/').next().unwrap_or(owner);
    let stem = basename.strip_suffix(".ko").unwrap_or(basename);
    format!("{stem}.ko")
}
