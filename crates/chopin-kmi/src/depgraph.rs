//! Resolve first-stage module dependencies and produce a deterministic load order.

use std::{
    collections::{BTreeMap, BTreeSet},
    fmt::{self, Write as _},
};

use crate::{
    elf::Module,
    render::{dot_string, json_array, json_string},
    symvers::{SymbolTable, module_key},
};

#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord)]
pub enum DependencyIssue {
    DuplicateModule {
        name: String,
        first: String,
        second: String,
    },
    MissingDependency {
        module: String,
        dependency: String,
    },
    ForbiddenImport {
        module: String,
        symbol: String,
    },
    MissingProvider {
        module: String,
        symbol: String,
        owner: Option<String>,
    },
    CrcMismatch {
        module: String,
        symbol: String,
        expected: u64,
        actual: u64,
    },
}

impl fmt::Display for DependencyIssue {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::DuplicateModule {
                name,
                first,
                second,
            } => write!(formatter, "duplicate module name {name}: {first}, {second}"),
            Self::MissingDependency { module, dependency } => {
                write!(formatter, "{module}: missing dependency {dependency}")
            }
            Self::ForbiddenImport { module, symbol } => {
                write!(formatter, "{module}: forbidden import {symbol}")
            }
            Self::MissingProvider {
                module,
                symbol,
                owner: Some(owner),
            } => write!(formatter, "{module}: missing provider {owner} for {symbol}"),
            Self::MissingProvider {
                module,
                symbol,
                owner: None,
            } => write!(formatter, "{module}: no export for {symbol}"),
            Self::CrcMismatch {
                module,
                symbol,
                expected,
                actual,
            } => write!(
                formatter,
                "{module}: CRC mismatch for {symbol}: expected {expected:#x}, found {actual:#x}"
            ),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DepGraph {
    dependencies: BTreeMap<String, BTreeSet<String>>,
    pub issues: BTreeSet<DependencyIssue>,
    pub cycle: Option<Vec<String>>,
    pub load_order: Vec<String>,
}

impl DepGraph {
    /// Analyze named modules. Keys are their installed `.ko` filenames; dependencies
    /// are resolved by filename and `.modinfo` name, normalizing dashes and underscores.
    /// An acyclic graph has a load order even if import validation reported issues.
    #[must_use]
    pub fn build(modules: &BTreeMap<String, Module>, exports: &SymbolTable) -> Self {
        let mut graph = Self {
            dependencies: BTreeMap::new(),
            issues: BTreeSet::new(),
            cycle: None,
            load_order: Vec::new(),
        };
        let mut known = BTreeMap::new();
        for (filename, module) in modules {
            for name in std::iter::once(filename.as_str()).chain(module.module_name()) {
                let name = module_key(name);
                if let Some(&first) = known.get(&name) {
                    if first != filename {
                        graph.issues.insert(DependencyIssue::DuplicateModule {
                            name,
                            first: String::clone(first),
                            second: filename.clone(),
                        });
                    }
                } else {
                    known.insert(name, filename);
                }
            }
        }
        for (filename, module) in modules {
            graph.dependencies.insert(
                filename.clone(),
                module_dependencies(filename, module, &known, exports, &mut graph.issues),
            );
        }
        match topological_order(&graph.dependencies) {
            Ok(order) => graph.load_order = order,
            Err(cycle) => graph.cycle = Some(cycle),
        }
        graph
    }

    #[must_use]
    pub fn dependencies(&self) -> &BTreeMap<String, BTreeSet<String>> {
        &self.dependencies
    }

    #[must_use]
    pub fn modules_load(&self) -> String {
        let mut output = String::new();
        for name in &self.load_order {
            let _ = writeln!(output, "{name}");
        }
        output
    }

    #[must_use]
    pub fn modules_dep(&self) -> String {
        let mut output = String::new();
        for (module, dependencies) in &self.dependencies {
            let _ = write!(output, "{module}:");
            for dependency in dependencies {
                let _ = write!(output, " {dependency}");
            }
            output.push('\n');
        }
        output
    }

    #[must_use]
    pub fn to_markdown(&self) -> String {
        let mut output = String::from("## Module dependencies\n\n~~~text\n");
        output.push_str(&self.modules_dep());
        output.push_str("~~~\n\n## Load order\n\n");
        if let Some(cycle) = &self.cycle {
            let _ = writeln!(output, "Cycle: {}", cycle.join(" → "));
        } else {
            output.push_str("~~~text\n");
            output.push_str(&self.modules_load());
            output.push_str("~~~\n");
        }
        if !self.issues.is_empty() {
            output.push_str("\n## Issues\n\n");
            for issue in &self.issues {
                let _ = writeln!(output, "- {issue}");
            }
        }
        output
    }

    #[must_use]
    pub fn to_json(&self) -> String {
        let dependencies: Vec<_> = self
            .dependencies
            .iter()
            .map(|(name, deps)| format!("    {}: {}", json_string(name), json_array(deps)))
            .collect();
        let cycle = self
            .cycle
            .as_ref()
            .map_or_else(|| "null".into(), json_array);
        format!(
            "{{\n  \"dependencies\": {{\n{}\n  }},\n  \"load_order\": {},\n  \"cycle\": {},\n  \"issues\": {}\n}}",
            dependencies.join(",\n"),
            json_array(&self.load_order),
            cycle,
            json_array(self.issues.iter().map(ToString::to_string))
        )
    }

    #[must_use]
    pub fn to_dot(&self) -> String {
        let mut output = String::from("digraph modules {\n");
        for (module, dependencies) in &self.dependencies {
            let node = dot_string(module);
            let _ = writeln!(output, "  {node};");
            for dependency in dependencies {
                let _ = writeln!(output, "  {node} -> {};", dot_string(dependency));
            }
        }
        output.push_str("}\n");
        output
    }
}

fn module_dependencies(
    filename: &str,
    module: &Module,
    known: &BTreeMap<String, &String>,
    exports: &SymbolTable,
    issues: &mut BTreeSet<DependencyIssue>,
) -> BTreeSet<String> {
    let mut dependencies = BTreeSet::new();
    for dependency in module.depends() {
        if let Some(&provider) = known.get(&module_key(&dependency)) {
            dependencies.insert(provider.clone());
        } else {
            issues.insert(DependencyIssue::MissingDependency {
                module: filename.into(),
                dependency,
            });
        }
    }
    for (crc, symbol) in &module.versions {
        if matches!(symbol.as_str(), "__symbol_get" | "__symbol_put") {
            issues.insert(DependencyIssue::ForbiddenImport {
                module: filename.into(),
                symbol: symbol.clone(),
            });
        }
        let Some(export) = exports.get(symbol) else {
            issues.insert(DependencyIssue::MissingProvider {
                module: filename.into(),
                symbol: symbol.clone(),
                owner: None,
            });
            continue;
        };
        if *crc != export.crc {
            issues.insert(DependencyIssue::CrcMismatch {
                module: filename.into(),
                symbol: symbol.clone(),
                expected: export.crc,
                actual: *crc,
            });
        }
        if export.owner == "vmlinux" {
            continue;
        }
        match known.get(&module_key(&export.owner)) {
            Some(&provider) => {
                dependencies.insert(provider.clone());
            }
            None => {
                issues.insert(DependencyIssue::MissingProvider {
                    module: filename.into(),
                    symbol: symbol.clone(),
                    owner: Some(export.owner.clone()),
                });
            }
        }
    }
    dependencies
}

fn topological_order(
    dependencies: &BTreeMap<String, BTreeSet<String>>,
) -> Result<Vec<String>, Vec<String>> {
    let mut waiting = BTreeMap::new();
    let mut dependents = BTreeMap::<_, Vec<_>>::new();
    let mut ready = BTreeSet::new();
    for (module, providers) in dependencies {
        if providers.is_empty() {
            ready.insert(module);
        }
        waiting.insert(module, providers.len());
        for provider in providers {
            dependents.entry(provider).or_default().push(module);
        }
    }
    let mut order = Vec::with_capacity(dependencies.len());
    while let Some(module) = ready.pop_first() {
        order.push(module.clone());
        for dependent in dependents.remove(module).unwrap_or_default() {
            if let Some(count) = waiting.get_mut(dependent) {
                *count -= 1;
                if *count == 0 {
                    ready.insert(dependent);
                }
            }
        }
    }
    if order.len() == dependencies.len() {
        return Ok(order);
    }

    let mut path = Vec::new();
    let mut positions = BTreeMap::new();
    let Some(mut current) = waiting
        .iter()
        .find_map(|(module, &count)| (count != 0).then_some(*module))
    else {
        unreachable!("incomplete topological order without blocked nodes");
    };
    loop {
        if let Some(start) = positions.insert(current, path.len()) {
            let mut cycle = path[start..].to_vec();
            cycle.push(current.clone());
            return Err(cycle);
        }
        path.push(current.clone());
        current = dependencies[current]
            .iter()
            .find(|provider| waiting[*provider] != 0)
            .expect("a blocked node has at least one blocked provider");
    }
}
