//! The flat string and integer fields used by gki/ksu/pin.toml.
use crate::Result;

#[derive(Debug, Default)]
pub struct Pin {
    pub repo: Option<String>,
    pub revision: Option<String>,
    pub path: Option<String>,
    pub version: Option<u32>,
}

fn string(value: &str) -> Result<String> {
    let mut chars = value.chars();
    let quote = chars
        .next()
        .filter(|c| matches!(c, '"' | '\''))
        .ok_or("expected a quoted string")?;
    let mut text = String::new();
    while let Some(ch) = chars.next() {
        if ch == quote {
            let rest = chars.as_str().trim_start();
            if text.is_empty() || !(rest.is_empty() || rest.starts_with('#')) {
                return Err(format!("invalid pin value {value}"));
            }
            return Ok(text);
        }
        if ch == '\\' && quote == '"' {
            text.push(match chars.next() {
                Some(c @ ('"' | '\\')) => c,
                _ => return Err("invalid escape in pin".into()),
            });
        } else {
            text.push(ch);
        }
    }
    Err("unterminated string in pin".into())
}

pub fn parse(text: &str) -> Result<Pin> {
    let mut pin = Pin::default();
    let mut active = true;
    for line in text.lines().map(str::trim) {
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        if line.starts_with('[') {
            active = matches!(
                line.split('#').next().unwrap_or_default().trim(),
                "[kernelsu]" | "[ksu]"
            );
            continue;
        }
        if !active {
            continue;
        }
        let (key, value) = line
            .split_once('=')
            .ok_or_else(|| format!("invalid pin line: {line}"))?;
        let value = value.trim();
        let field = match key.trim() {
            "repo" => &mut pin.repo,
            "tag" | "commit" | "rev" => &mut pin.revision,
            "path" => &mut pin.path,
            "version" => {
                if pin.version.is_some() {
                    return Err("duplicate version".into());
                }
                pin.version = Some(
                    value
                        .split('#')
                        .next()
                        .unwrap_or_default()
                        .trim()
                        .parse()
                        .map_err(|_| "invalid KernelSU version")?,
                );
                continue;
            }
            _ => continue,
        };
        if field.replace(string(value)?).is_some() {
            return Err(format!("duplicate KernelSU pin field: {key}"));
        }
    }
    if pin.path.is_none() && (pin.repo.is_none() || pin.revision.is_none()) {
        return Err("expected KernelSU path or repo and rev/tag/commit".into());
    }
    Ok(pin)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pin_variants_and_comments() {
        for key in ["rev", "tag", "commit"] {
            let pin = parse(&format!(
                "[kernelsu]\nrepo = 'org/#repo' # test\n{key} = \"abc\"\nversion=123 # ok"
            ))
            .unwrap();
            assert_eq!(pin.repo.as_deref(), Some("org/#repo"));
            assert_eq!(pin.revision.as_deref(), Some("abc"));
            assert_eq!(pin.version, Some(123));
        }
        assert_eq!(
            parse("path='local source'").unwrap().path.as_deref(),
            Some("local source")
        );
        for bad in [
            "",
            "repo='r'",
            "path=''",
            "path='missing",
            "repo='r'\nrev='x'\ncommit='y'",
        ] {
            assert!(parse(bad).is_err());
        }
    }
}
