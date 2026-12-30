//! What Xenon's source has for each operation.

use crate::inventory::{self as inv, Area, Item};
use crate::repo::{re, Repo};
use crate::Result;
use std::collections::{BTreeMap, BTreeSet};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Implemented,
    /// The source itself says the implementation is incomplete.
    Partial,
    /// The source itself says this only pretends to work.
    Stub,
    Missing,
}

#[derive(Clone, Debug, PartialEq)]
pub struct Signal {
    pub kind: Kind,
    pub detail: String,
}

fn signal(kind: Kind, detail: impl Into<String>) -> Signal {
    Signal { kind, detail: detail.into() }
}

/// What the code that registers an export says about it.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Declaration {
    pub handler: String,
    /// `Partial` or `Stub` when it declares a limitation.
    pub limit: Option<Kind>,
    pub note: String,
}

/// One or more adjacent C++ string literals.
const STRINGS: &str = r#"(?:"(?:[^"\\]|\\.)*"\s*)+"#;

fn unquote(literals: &str) -> String {
    let parts = re(r#""((?:[^"\\]|\\.)*)""#).captures_iter(literals).map(|m| m[1].to_string()).collect::<String>();
    parts.replace("\\\"", "\"").replace("\\\\", "\\")
}

/// The remaining arguments of a C++ call, up to its closing parenthesis.
fn arguments(text: &str) -> Vec<&str> {
    let bytes = text.as_bytes();
    let (mut found, mut start, mut depth, mut at) = (Vec::new(), 0, 0i32, 0);
    while at < bytes.len() {
        match bytes[at] {
            quote @ (b'"' | b'\'') => {
                at += 1;
                while at < bytes.len() && bytes[at] != quote {
                    at += if bytes[at] == b'\\' { 2 } else { 1 };
                }
            }
            b'/' if bytes.get(at + 1) == Some(&b'/') => at += text[at..].find('\n').unwrap_or(text.len() - at),
            b'(' | b'{' | b'[' => depth += 1,
            b')' | b'}' | b']' if depth == 0 => break,
            b')' | b'}' | b']' => depth -= 1,
            b',' if depth == 0 => {
                found.push(text[start..at].trim());
                start = at + 1;
            }
            _ => {}
        }
        at += 1;
    }
    found.push(text[start..at.min(text.len())].trim());
    found
}

/// Reads the ways Xenon registers exports: table rows, descriptors filled in
/// by hand, and calls to a helper. `check --registry` compares the result
/// with the built program, so a new way cannot go unnoticed.
pub fn declarations(repo: &Repo, paths: &[String]) -> Result<BTreeMap<String, Declaration>> {
    let mut found: BTreeMap<String, Declaration> = BTreeMap::new();
    let row = re(&format!(
        "{}{}",
        r#"\{\s*0x[0-9A-Fa-f]+u?\s*,\s*"([A-Za-z_]\w*)"\s*,\s*(&?[A-Za-z_][\w:]*|\[[^\]]*\])"#,
        format_args!(r"(?:[^,{{}}]*)?(?:,\s*(true|false)\b(?:\s*,\s*({STRINGS}))?)?")
    ));
    for path in paths {
        let text = repo.read(path)?;
        for m in row.captures_iter(&text) {
            let handler = &m[2];
            if matches!(handler, "true" | "false" | "nullptr") {
                continue; // A data row, such as one of the printf variants.
            }
            let entry = found.entry(m[1].to_string()).or_default();
            entry.handler = if handler.starts_with('[') { "lambda".into() } else { handler.trim_start_matches('&').into() };
            if m.get(3).is_some_and(|partial| partial.as_str() == "true") {
                entry.limit = Some(Kind::Partial);
                entry.note = m.get(4).map(|note| unquote(note.as_str())).unwrap_or_default();
            }
        }

        for segment in text.split("register_export(") {
            // One descriptor may register several names from a list of pairs.
            let mut names: BTreeSet<_> =
                re(r#"\w+\.name\s*=\s*"([A-Za-z_]\w*)"\s*;"#).captures_iter(segment).map(|m| m[1].to_string()).collect();
            names.extend(
                re(r#"std::pair\{\s*ordinal::(\w+)\s*,\s*"(\w+)"\s*\}"#)
                    .captures_iter(segment)
                    .filter(|m| m[1] == m[2])
                    .map(|m| m[1].to_string()),
            );
            if names.len() != 1 && re(r"\bExportDescriptor\s+\w+").find_iter(segment).count() != 1 {
                continue;
            }
            let stubbed = segment.contains("ExportRequirement::Stubbed");
            let partial = re(r"\w+\.partial\s*=\s*true\s*;").is_match(segment);
            let handler = re(r"\w+\.handler\s*=\s*&?([A-Za-z_][\w:]*)").captures(segment);
            let note = re(&format!(r"\w+\.partial_note\s*=\s*({STRINGS});")).captures(segment);
            for name in names {
                let entry = found.entry(name).or_default();
                if let Some(m) = &handler {
                    entry.handler = m[1].to_string();
                }
                if stubbed || partial {
                    entry.limit = Some(if stubbed { Kind::Stub } else { Kind::Partial });
                    entry.note = note.as_ref().map(|m| unquote(&m[1])).unwrap_or_default();
                }
            }
        }

        // helper(registry, ordinal::Name, "Name", handler[, note])
        for m in re(r#"\bordinal::(\w+)\s*,\s*"(\w+)"\s*,"#).captures_iter(&text).filter(|m| m[1] == m[2]) {
            let arguments = arguments(&text[m.get(0).unwrap().end()..]);
            let entry = found.entry(m[1].to_string()).or_default();
            entry.handler = match arguments[0].starts_with('[') {
                true => "lambda".into(),
                false => arguments[0].trim_start_matches('&').into(),
            };
            let Some(note) = arguments.get(1).filter(|note| **note != "nullptr") else { continue };
            entry.limit = Some(Kind::Partial);
            entry.note = match note.starts_with('"') {
                true => unquote(note),
                false => re(&format!(r"\b{}\b[^=;]*=\s*({STRINGS});", regex::escape(note)))
                    .captures(&text)
                    .map(|c| unquote(&c[1]))
                    .unwrap_or_default(),
            };
        }
    }
    Ok(found)
}

/// Instruction names a set of files handles, whole or by family prefix.
struct Handled {
    exact: BTreeMap<String, String>,
    prefixes: Vec<(String, String)>,
}

impl Handled {
    fn scan(repo: &Repo, dir: &str) -> Result<Self> {
        let mut handled = Handled { exact: BTreeMap::new(), prefixes: Vec::new() };
        for path in repo.files(dir, &[".cpp"]) {
            let text = repo.read(&path)?;
            for m in re(r#""([a-z][a-z0-9.]*)""#).captures_iter(&text) {
                handled.exact.entry(m[1].to_string()).or_insert_with(|| path.clone());
            }
            for m in re(r#"\bstarts(?:_with)?\(\s*(?:\w+\s*,\s*)?"([a-z][a-z0-9.]*)""#).captures_iter(&text) {
                handled.prefixes.push((m[1].to_string(), path.clone()));
            }
        }
        Ok(handled)
    }

    fn find(&self, name: &str) -> Option<String> {
        if let Some(path) = self.exact.get(name) {
            return Some(format!("handled in {path}"));
        }
        let family = self.prefixes.iter().filter(|(prefix, _)| name.starts_with(prefix)).max_by_key(|(p, _)| p.len())?;
        Some(format!("handled with the {}* family in {}", family.0, family.1))
    }
}

/// From `signature` to the end of that function.
pub fn function_body<'t>(text: &'t str, signature: &str) -> Result<&'t str> {
    let start = text.find(signature).ok_or(format!("source function missing: {signature}"))?;
    let body = &text[start..];
    Ok(body.find("\n}\n").map_or(body, |end| &body[..end]))
}

fn numbers(text: &str) -> BTreeSet<String> {
    re(r"\bcase\s+(\d+)\s*:").captures_iter(text).map(|m| m[1].to_string()).collect()
}

/// Each `case` of the texture fetch switch, with what its code does.
fn fetch_forms(body: &str) -> BTreeMap<String, Signal> {
    let mut forms = BTreeMap::new();
    let (mut labels, mut code, mut open): (Vec<String>, String, bool) = (Vec::new(), String::new(), false);
    let mut close = |labels: &mut Vec<String>, code: &mut String| {
        let form = if !code.contains("unsupported") {
            signal(Kind::Implemented, "translated")
        } else if re(r"\bif\s*\(").is_match(code) {
            signal(Kind::Partial, "rejected in some shader stages")
        } else {
            signal(Kind::Missing, "the shader translator rejects it")
        };
        for label in labels.drain(..) {
            forms.insert(label, form.clone());
        }
        code.clear();
    };
    for line in body.lines() {
        let line = line.split("//").next().unwrap_or_default();
        match re(r"^\s*case\s+(\d+)\s*:(.*)$").captures(line) {
            Some(m) => {
                if open {
                    close(&mut labels, &mut code);
                }
                labels.push(m[1].to_string());
                code.push_str(&m[2]);
                open = !m[2].trim().is_empty();
            }
            None => {
                code.push_str(line);
                code.push('\n');
                open = true;
            }
        }
    }
    close(&mut labels, &mut code);
    forms
}

pub fn scan(repo: &Repo, items: &[Item]) -> Result<BTreeMap<String, Signal>> {
    let kernel = declarations(repo, &inv::kernel_sources(repo))?;
    let xam = declarations(repo, &inv::xam_sources(repo))?;
    let lifter = Handled::scan(repo, "src/cpu/ppc/lifter")?;
    let fallback = Handled::scan(repo, "src/cpu/codegen/fallback/interpreter")?;
    let lower = repo.read(inv::SHADER_TRANSLATION)?;
    let vector = numbers(function_body(&lower, "std::string vector_operation(")?);
    let scalar = numbers(function_body(&lower, "std::string scalar_operation(")?);
    let fetches = fetch_forms(inv::fetch_switch(&lower)?);
    let processor = repo.read(inv::COMMAND_PROCESSOR)?;
    let type3 = function_body(&processor, "void CommandProcessor::execute_type3(")?;
    let executed: BTreeSet<_> = re(r"(?:header\.opcode\s*==\s*|case\s+)Type3Opcode::(\w+)")
        .captures_iter(type3)
        .map(|m| m[1].to_string())
        .collect();
    let groups = inv::pm4_groups(&processor)?;

    let export = |item: &Item, known: &BTreeMap<String, Declaration>| {
        if item.source.is_empty() {
            return signal(Kind::Missing, "not registered");
        }
        match known.get(&item.name) {
            Some(Declaration { limit: Some(kind), note, .. }) => {
                signal(*kind, if note.is_empty() { "its registration declares a limitation" } else { note })
            }
            Some(known) if !known.handler.is_empty() => signal(Kind::Implemented, format!("handler {}", known.handler)),
            _ if item.group == "Variables" => signal(Kind::Implemented, "kernel variable"),
            _ => signal(Kind::Implemented, "registered"),
        }
    };
    let translated = |yes: bool| match yes {
        true => signal(Kind::Implemented, "translated"),
        false => signal(Kind::Missing, "the shader translator has no code for it"),
    };
    let one = |item: &Item| -> Signal {
        let number = item.id.rsplit(':').next().unwrap_or_default();
        match item.area {
            Area::Kernel => export(item, &kernel),
            Area::Xam => export(item, &xam),
            Area::Ppc => match lifter.find(&item.name).or_else(|| fallback.find(&item.name)) {
                Some(detail) => signal(Kind::Implemented, detail),
                None => signal(Kind::Missing, "neither the recompiler nor the interpreter names it"),
            },
            Area::Shader if item.id.starts_with("shader:control:") => {
                translated(re(&format!(r"ControlFlowOpcode::{}\b", item.name)).is_match(&lower))
            }
            Area::Shader if item.id.starts_with("shader:vector:") => translated(vector.contains(number)),
            Area::Shader if item.id.starts_with("shader:scalar:") => translated(scalar.contains(number)),
            Area::Shader if item.id.starts_with("shader:texture:") => {
                fetches.get(number).cloned().unwrap_or_else(|| translated(false))
            }
            Area::Shader => signal(Kind::Implemented, "decoded and translated"),
            Area::Pm4 if item.id.starts_with("pm4:header:") => {
                let handler = format!("CommandProcessor::execute_type{}(", item.name.trim_start_matches("Type"));
                match processor.contains(&handler) || processor.contains(&format!("PacketType::{}:", item.name)) {
                    true => signal(Kind::Implemented, "executed"),
                    false => signal(Kind::Missing, "the command processor does not name it"),
                }
            }
            Area::Pm4 if executed.contains(&item.name) || groups.get(&item.name) == Some(&"Drawing") => {
                signal(Kind::Implemented, "executed")
            }
            Area::Pm4 if groups.contains_key(&item.name) => {
                signal(Kind::Partial, "recorded, but the command processor does not execute it")
            }
            Area::Pm4 => signal(Kind::Missing, "passed over without being executed"),
        }
    };
    Ok(items.iter().map(|item| (item.id.clone(), one(item))).collect())
}

/// Differences between the source scan and an "import-scanner --registry"
/// listing, which says what the built program really registers. The scan may
/// know more exports, because some depend on how Xenon was configured.
pub fn compare_with_registry(repo: &Repo, listing: &str) -> Result<Vec<String>> {
    let kernel = (inv::kernel_registrations(repo)?, declarations(repo, &inv::kernel_sources(repo))?);
    let xam = (inv::xam_registrations(repo)?, declarations(repo, &inv::xam_sources(repo))?);
    let (mut differences, mut seen) = (Vec::new(), 0);
    for line in listing.lines() {
        // library, ordinal, name, kind, requirement, partial, note
        let fields: Vec<_> = line.trim_end_matches('\r').split('\t').collect();
        let (rows, declared) = match fields[0].trim_end_matches(".exe").trim_end_matches(".xex") {
            "xboxkrnl" if fields.len() > 5 => &kernel,
            "xam" if fields.len() > 5 => &xam,
            _ => continue,
        };
        seen += 1;
        let name = fields[2];
        if rows.get(name).map(|row| row.0) != fields[1].parse().ok() {
            differences.push(format!("{name} is registered at {} but the scan does not find it there", fields[1]));
            continue;
        }
        let limited = fields[4] == "stubbed" || fields[5] == "1";
        if limited != declared.get(name).is_some_and(|d| d.limit.is_some()) {
            let what = if limited { "declares a limitation the scan misses" } else { "has no limitation, but the scan reads one" };
            differences.push(format!("{name} {what}"));
        }
    }
    match seen {
        0 => Err("the registry listing holds no exports".into()),
        _ => Ok(differences),
    }
}
