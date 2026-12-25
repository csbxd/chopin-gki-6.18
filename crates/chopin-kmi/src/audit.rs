//! Compare candidate kernel exports and module imports against a reference KMI.

use std::{
    collections::{BTreeMap, BTreeSet},
    fmt::Write as _,
};

use crate::{
    elf::parse_module,
    render::{json_array, json_string},
    sha256::sha256_hex,
    symvers::{SymbolTable, parse_kmi_list, parse_symvers, provider_file},
};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ModuleAudit {
    pub sha256: String,
    pub outside_kmi_core: BTreeSet<String>,
    pub outside_kmi_peers: BTreeMap<String, BTreeSet<String>>,
    pub unresolved_imports: BTreeSet<String>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AuditReport {
    pub required: usize,
    pub present: usize,
    pub crc_changed: BTreeSet<String>,
    pub provider_moved: BTreeSet<String>,
    pub missing: BTreeSet<String>,
    pub extra_core_exports: BTreeSet<String>,
    pub reference_symvers_sha256: String,
    pub candidate_symvers_sha256: String,
    pub kmi_list_sha256: String,
    pub modules: BTreeMap<String, ModuleAudit>,
}

/// Audit the supplied text and optional named module blobs. Pass an empty module slice
/// for an export-only audit. Hashes cover the exact input bytes, including whitespace.
///
/// # Errors
/// Returns an error for malformed inputs, missing required reference exports, or duplicate module names.
pub fn audit_kmi(
    reference_symvers: &str,
    kmi_list: &str,
    candidate_symvers: &str,
    modules: &[(String, Vec<u8>)],
) -> Result<AuditReport, String> {
    let reference =
        parse_symvers(reference_symvers).map_err(|error| format!("reference: {error}"))?;
    let candidate =
        parse_symvers(candidate_symvers).map_err(|error| format!("candidate: {error}"))?;
    let required = parse_kmi_list(kmi_list);
    let mut report = AuditReport {
        required: required.len(),
        present: 0,
        crc_changed: BTreeSet::new(),
        provider_moved: BTreeSet::new(),
        missing: BTreeSet::new(),
        extra_core_exports: candidate
            .iter()
            .filter(|(symbol, entry)| entry.owner == "vmlinux" && !reference.contains_key(*symbol))
            .map(|(symbol, _)| symbol.clone())
            .collect(),
        reference_symvers_sha256: sha256_hex(reference_symvers.as_bytes()),
        candidate_symvers_sha256: sha256_hex(candidate_symvers.as_bytes()),
        kmi_list_sha256: sha256_hex(kmi_list.as_bytes()),
        modules: BTreeMap::new(),
    };
    for symbol in &required {
        let expected = reference
            .get(symbol)
            .ok_or_else(|| format!("required symbol {symbol} is absent from reference"))?;
        if let Some(actual) = candidate.get(symbol) {
            report.present += 1;
            if actual.crc != expected.crc {
                report.crc_changed.insert(symbol.clone());
            }
            if actual.owner != expected.owner {
                report.provider_moved.insert(symbol.clone());
            }
        } else {
            report.missing.insert(symbol.clone());
        }
    }
    for (name, bytes) in modules {
        let result = audit_module(bytes, &required, &candidate)
            .map_err(|error| format!("{name}: {error}"))?;
        if report.modules.insert(name.clone(), result).is_some() {
            return Err(format!("duplicate module {name}"));
        }
    }
    Ok(report)
}

fn audit_module(
    bytes: &[u8],
    required: &BTreeSet<String>,
    candidate: &SymbolTable,
) -> Result<ModuleAudit, String> {
    let mut audit = ModuleAudit {
        sha256: sha256_hex(bytes),
        outside_kmi_core: BTreeSet::new(),
        outside_kmi_peers: BTreeMap::new(),
        unresolved_imports: BTreeSet::new(),
    };
    for (_, symbol) in parse_module(bytes)?.versions {
        match candidate.get(&symbol) {
            None => {
                audit.unresolved_imports.insert(symbol);
            }
            Some(_) if required.contains(&symbol) => (),
            Some(entry) if entry.owner == "vmlinux" => {
                audit.outside_kmi_core.insert(symbol);
            }
            Some(entry) => {
                audit
                    .outside_kmi_peers
                    .entry(provider_file(&entry.owner))
                    .or_default()
                    .insert(symbol);
            }
        }
    }
    Ok(audit)
}

impl AuditReport {
    #[must_use]
    pub fn to_json(&self) -> String {
        let mut output = format!(
            "{{\n  \"required\": {},\n  \"present\": {},\n  \"reference_symvers_sha256\": {},\n  \"candidate_symvers_sha256\": {},\n  \"kmi_list_sha256\": {},\n",
            self.required,
            self.present,
            json_string(&self.reference_symvers_sha256),
            json_string(&self.candidate_symvers_sha256),
            json_string(&self.kmi_list_sha256),
        );
        for (key, values) in [
            ("crc_changed", &self.crc_changed),
            ("provider_moved", &self.provider_moved),
            ("missing", &self.missing),
            ("extra_core_exports", &self.extra_core_exports),
        ] {
            let _ = writeln!(output, "  \"{key}\": {},", json_array(values));
        }
        let modules: Vec<_> = self.modules.iter().map(|(name, module)| {
            let peers: Vec<_> = module.outside_kmi_peers.iter().map(|(provider, symbols)| {
                format!("{}: {}", json_string(provider), json_array(symbols))
            }).collect();
            format!("    {}: {{\"sha256\": {}, \"outside_kmi_core\": {}, \"outside_kmi_peers\": {{{}}}, \"unresolved_imports\": {}}}",
                json_string(name), json_string(&module.sha256), json_array(&module.outside_kmi_core),
                peers.join(", "), json_array(&module.unresolved_imports))
        }).collect();
        let _ = write!(
            output,
            "  \"modules\": {{\n{}\n  }}\n}}",
            modules.join(",\n")
        );
        output
    }

    #[must_use]
    pub fn to_text(&self) -> String {
        let mut output = format!(
            "Required symbols: {}\nPresent symbols: {}\n",
            self.required, self.present
        );
        for (label, symbols) in [
            ("CRC changed", &self.crc_changed),
            ("Provider moved", &self.provider_moved),
            ("Missing", &self.missing),
            ("Extra core exports", &self.extra_core_exports),
        ] {
            write_symbols(&mut output, label, symbols);
        }
        let _ = writeln!(
            output,
            "Reference Module.symvers SHA-256: {}\nCandidate Module.symvers SHA-256: {}\nKMI list SHA-256: {}",
            self.reference_symvers_sha256, self.candidate_symvers_sha256, self.kmi_list_sha256
        );
        for (name, module) in &self.modules {
            let _ = writeln!(output, "Module {name} (SHA-256: {})", module.sha256);
            write_symbols(
                &mut output,
                "  Outside KMI (vmlinux)",
                &module.outside_kmi_core,
            );
            for (provider, symbols) in &module.outside_kmi_peers {
                write_symbols(&mut output, &format!("  Outside KMI ({provider})"), symbols);
            }
            write_symbols(
                &mut output,
                "  Unresolved imports",
                &module.unresolved_imports,
            );
        }
        output
    }
}

fn write_symbols(output: &mut String, label: &str, symbols: &BTreeSet<String>) {
    let _ = writeln!(
        output,
        "{label} ({}): {}",
        symbols.len(),
        symbols
            .iter()
            .map(String::as_str)
            .collect::<Vec<_>>()
            .join(", ")
    );
}
