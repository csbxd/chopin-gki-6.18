use std::{
    collections::{BTreeMap, BTreeSet},
    path::Path,
};

use crate::{Args, Result, entries, read, read_text};
use chopin_kmi::{
    audit::audit_kmi, depgraph::DepGraph, parse_kmi_list, parse_module, parse_symvers,
};

pub type Modules = Vec<(String, Vec<u8>)>;

pub fn modules(dir: &Path, selection: &[&str]) -> Result<Modules> {
    let names: BTreeSet<_> = selection.iter().copied().collect();
    if names.len() != selection.len() {
        return Err("duplicate --module".into());
    }
    let mut files = BTreeMap::new();
    let mut dirs = vec![dir.to_owned()];
    while let Some(dir) = dirs.pop() {
        for path in entries(&dir)? {
            if path.is_dir() && !path.is_symlink() {
                dirs.push(path);
            } else if path.extension().is_some_and(|ext| ext == "ko") {
                let name = path
                    .file_name()
                    .and_then(|s| s.to_str())
                    .ok_or_else(|| format!("invalid module name: {}", path.display()))?;
                if (names.is_empty() || names.contains(name))
                    && files.insert(name.to_owned(), path.clone()).is_some()
                {
                    return Err(format!("duplicate module filename {name}"));
                }
            }
        }
    }
    for name in names {
        if !files.contains_key(name) {
            return Err(format!("module not found: {name}"));
        }
    }
    files
        .into_iter()
        .map(|(name, path)| Ok((name, read(&path)?)))
        .collect()
}

fn symvers(dir: &Path) -> Result<String> {
    for name in [
        "Module.symvers",
        "kernel_aarch64_Module.symvers",
        "vmlinux.symvers",
    ] {
        let path = dir.join(name);
        if path.is_file() {
            return read_text(&path);
        }
    }
    Err(format!("no Module.symvers in {}", dir.display()))
}

pub fn audit(args: &Args) -> Result {
    let reference = args.path("--reference")?;
    let files = args
        .get("--modules-dir")
        .map(|dir| modules(Path::new(dir), &[]))
        .transpose()?
        .unwrap_or_default();
    let report = audit_kmi(
        &symvers(reference)?,
        &read_text(&reference.join("abi_symbollist.raw"))?,
        &symvers(args.path("--candidate")?)?,
        &files,
    )?;
    if args.get("--json").is_some() {
        println!("{}", report.to_json());
    } else {
        print!("{}", report.to_text());
    }
    if !report.missing.is_empty()
        || !report.crc_changed.is_empty()
        || !report.provider_moved.is_empty()
        || report
            .modules
            .values()
            .any(|m| !m.outside_kmi_core.is_empty())
    {
        return Err("KMI audit failed".into());
    }
    Ok(())
}

pub fn graph(files: &Modules, symvers: Option<&Path>, kmi: Option<&Path>) -> Result<DepGraph> {
    let exports = symvers
        .map(|path| parse_symvers(&read_text(path)?))
        .transpose()?
        .unwrap_or_default();
    if let Some(path) = kmi {
        let _ = parse_kmi_list(&read_text(path)?);
    }
    let mut parsed = BTreeMap::new();
    for (name, bytes) in files {
        let mut module = parse_module(bytes).map_err(|e| format!("{name}: {e}"))?;
        // Without an export table, only .modinfo dependencies are resolvable.
        if symvers.is_none() {
            module.versions.clear();
        }
        parsed.insert(name.clone(), module);
    }
    Ok(DepGraph::build(&parsed, &exports))
}

pub fn check(graph: &DepGraph) -> Result {
    if let Some(cycle) = &graph.cycle {
        eprintln!("dependency cycle: {}", cycle.join(" -> "));
    }
    for issue in &graph.issues {
        eprintln!("{issue}");
    }
    if graph.cycle.is_some() || !graph.issues.is_empty() {
        return Err("invalid module dependencies".into());
    }
    Ok(())
}

pub fn depgraph(args: &Args) -> Result {
    let files = modules(args.path("--modules-dir")?, &[])?;
    let graph = graph(
        &files,
        Some(args.path("--symvers")?),
        args.get("--kmi-list").map(Path::new),
    )?;
    match args.get("--format").unwrap_or("text") {
        "text" => print!(
            "modules.dep:\n{}modules.load:\n{}",
            graph.modules_dep(),
            graph.modules_load()
        ),
        "markdown" => print!("{}", graph.to_markdown()),
        "json" => println!("{}", graph.to_json()),
        "dot" => print!("{}", graph.to_dot()),
        other => return Err(format!("unknown format {other}")),
    }
    check(&graph)?;
    if let Some(kmi_path) = args.get("--kmi-list") {
        let allowed = parse_kmi_list(&read_text(Path::new(kmi_path))?);
        let exports = parse_symvers(&read_text(args.path("--symvers")?)?)?;
        let mut outside = Vec::new();
        for (name, bytes) in &files {
            for (_, symbol) in parse_module(bytes)
                .map_err(|error| format!("{name}: {error}"))?
                .versions
            {
                if !allowed.contains(&symbol)
                    && exports
                        .get(&symbol)
                        .is_some_and(|entry| entry.owner == "vmlinux")
                {
                    outside.push(format!("{name}: {symbol}"));
                }
            }
        }
        if !outside.is_empty() {
            return Err(format!(
                "outside-KMI vmlinux imports: {}",
                outside.join(", ")
            ));
        }
    }
    Ok(())
}
