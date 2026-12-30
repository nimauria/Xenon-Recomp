//! `coverage.json`: the classifications a person has reviewed.
//!
//! Every claim is checked against the source: the implementation and test it
//! names must exist, and the test must be compiled into the CTest target.

use crate::inventory::Item;
use crate::model::Problem;
use crate::repo::{re, Repo};
use crate::Result;
use serde_json::{Map, Value};
use std::collections::{BTreeMap, BTreeSet};

pub const PATH: &str = "tools/coverage/coverage.json";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Reviewed {
    Verified,
    ImplementedUnverified,
    Partial,
    Stub,
    Unimplemented,
}

impl Reviewed {
    fn parse(text: &str) -> Option<Self> {
        Some(match text {
            "verified" => Self::Verified,
            "implemented_unverified" => Self::ImplementedUnverified,
            "partial" => Self::Partial,
            "stub" => Self::Stub,
            "unimplemented" => Self::Unimplemented,
            _ => return None,
        })
    }

    pub fn id(self) -> &'static str {
        match self {
            Self::Verified => "verified",
            Self::ImplementedUnverified => "implemented_unverified",
            Self::Partial => "partial",
            Self::Stub => "stub",
            Self::Unimplemented => "unimplemented",
        }
    }
}

#[derive(Clone, Debug)]
pub struct Entry {
    pub state: Reviewed,
    /// CTest target that has to pass for `verified`.
    pub target: Option<String>,
    pub fields: Map<String, Value>,
}

/// CTest target -> test sources compiled into it.
pub type Targets = BTreeMap<String, BTreeSet<String>>;

/// Expands `foreach(x IN ITEMS a b)` and the file's own `function(...)`s, the
/// two ways the test lists build target names from pieces.
fn expand(cmake: &str) -> String {
    let mut text = re(r"(?m)#[^\n]*$").replace_all(cmake, "").to_string();
    let functions: Vec<_> = re(r"(?s)\bfunction\(([\w ]+)\)(.*?)\bendfunction\(\)")
        .captures_iter(&text)
        .map(|m| (m[1].split_whitespace().map(String::from).collect::<Vec<_>>(), m[2].to_string(), m[0].to_string()))
        .collect();
    let mut count = 0;
    for (signature, body, whole) in functions {
        text = text.replace(&whole, "");
        let call = format!(r#"(?m)^\s*{}\(([\w\s./"-]*)\)"#, signature[0]);
        let calls: Vec<_> = re(&call).captures_iter(&text).map(|m| (m[0].to_string(), m[1].to_string())).collect();
        for (whole_call, arguments) in calls {
            // Each call gets its own variables.
            count += 1;
            let mut made = body.clone();
            for m in re(r"\bset\(\s*(\w+)").captures_iter(&body) {
                made = made.replace(&format!("${{{}}}", &m[1]), &format!("${{{}_{count}}}", &m[1]));
            }
            for (name, value) in signature[1..].iter().zip(arguments.split_whitespace()) {
                made = made.replace(&format!("${{{name}}}"), value.trim_matches('"'));
            }
            // The call stays, because some functions are known by name below.
            text = text.replacen(&whole_call, &format!("{whole_call}\n{made}"), 1);
        }
    }
    let loops = re(r"(?s)\bforeach\((\w+)(?:\s+IN\s+ITEMS)?\s+([^)$]*)\)(.*?)\bendforeach\([^)]*\)");
    loops
        .replace_all(&text, |m: &regex::Captures| {
            let variable = format!("${{{}}}", &m[1]);
            m[2].split_whitespace().map(|value| m[3].replace(&variable, value)).collect::<String>()
        })
        .to_string()
}

pub fn ctest_targets(repo: &Repo) -> Result<Targets> {
    let mut targets = Targets::new();
    for file in repo.files("tests", &["CMakeLists.txt"]) {
        let text = expand(&repo.read(&file)?);
        let dir = file.rsplit_once('/').map_or("", |(dir, _)| dir);
        let registered: BTreeSet<_> =
            re(r#"\badd_test\s*\(\s*NAME\s+"?(\w+)"#).captures_iter(&text).map(|m| m[1].to_string()).collect();
        let sources_in = |list: &str| -> BTreeSet<_> {
            re(r"[\w/.-]+\.cpp").find_iter(list).map(|s| format!("{dir}/{}", s.as_str())).collect()
        };
        // A target can also be run under another test name.
        let commands: BTreeSet<_> =
            re(r"\bCOMMAND\s+(\w+)").captures_iter(&text).map(|m| m[1].to_string()).collect();
        for m in re(r"(?s)\b(add_executable|xenon_add_standalone_test)\s*\(\s*(\w+)\s+(.*?)\)").captures_iter(&text) {
            if &m[1] == "add_executable" && !registered.contains(&m[2]) && !commands.contains(&m[2]) {
                continue;
            }
            let mut sources = sources_in(&m[3]);
            // A test compiled from generated code also tests what the
            // generator asked for, so the generator's source is part of it.
            for output in re(r#""(\$\{\w+\})""#).captures_iter(&m[3]) {
                let made_by = format!(r#"OUTPUT\s+"{}"[^)]*?\bCOMMAND\s+(\w+)"#, regex::escape(&output[1]));
                if let Some(generator) = re(&made_by).captures(&text) {
                    let build = format!(r"(?s)\badd_executable\s*\(\s*{}\s+(.*?)\)", &generator[1]);
                    sources.extend(re(&build).captures(&text).map(|c| sources_in(&c[1])).unwrap_or_default());
                }
            }
            if let Some(earlier) = targets.insert(m[2].to_string(), sources.clone()) {
                if earlier != sources {
                    return Err(format!("CTest target {} is defined twice", &m[2]));
                }
            }
        }
    }
    Ok(targets)
}

/// What is wrong with an entry. A wrong test trace only costs the entry its
/// `verified` state; anything else makes the whole entry unusable.
struct Fault {
    kind: &'static str,
    detail: String,
}

impl Fault {
    fn entry(detail: impl Into<String>) -> Self {
        Fault { kind: "invalid_manifest_entry", detail: detail.into() }
    }

    fn test(detail: impl Into<String>) -> Self {
        Fault { kind: "broken_test_reference", detail: detail.into() }
    }
}

const FIELDS: [&str; 10] = [
    "id", "state", "kind", "implementation", "implementation_token", "test", "test_token", "test_target", "shared_test", "note",
];
const TEST_FIELDS: [&str; 4] = ["test", "test_token", "test_target", "shared_test"];

struct Checker<'a> {
    repo: &'a Repo,
    names: BTreeMap<&'a str, &'a str>,
    targets: &'a Targets,
    /// (target, token) -> (operation, whether it allows sharing).
    used: BTreeMap<(String, String), (String, bool)>,
}

impl Checker<'_> {
    fn text<'v>(row: &'v Map<String, Value>, field: &str) -> Option<&'v str> {
        row.get(field).and_then(Value::as_str).filter(|text| !text.trim().is_empty())
    }

    fn implementation(&self, id: &str, row: &Map<String, Value>) -> std::result::Result<Reviewed, Fault> {
        if let Some(unknown) = row.keys().find(|key| !FIELDS.contains(&key.as_str())) {
            return Err(Fault::entry(format!("unknown field {unknown}")));
        }
        let state = Self::text(row, "state").and_then(Reviewed::parse);
        let state = state.ok_or_else(|| Fault::entry("invalid reviewed state"))?;
        let limited = matches!(state, Reviewed::Partial | Reviewed::Stub | Reviewed::Unimplemented);
        if limited && Self::text(row, "note").is_none() {
            return Err(Fault::entry(format!("a {} entry needs a note that says why", state.id())));
        }
        let fallback = Some("fallback");
        if row.contains_key("kind") && (state != Reviewed::Partial || Self::text(row, "kind") != fallback) {
            return Err(Fault::entry("invalid implementation kind"));
        }
        if row.get("shared_test").is_some_and(|value| *value != Value::Bool(true)) {
            return Err(Fault::entry("shared_test can only be true"));
        }
        let path = Self::text(row, "implementation").filter(|p| p.starts_with("src/") || p.starts_with("include/"));
        let path = path.ok_or_else(|| Fault::entry("it names no implementation file"))?;
        let token = Self::text(row, "implementation_token").unwrap_or(self.names[id]);
        let here = self.repo.read(path);
        if here.as_ref().is_ok_and(|text| text.contains(token)) {
            return Ok(state);
        }
        // Say where the code went, so a moved file is a one-line fix.
        let moved = self.repo.files("src", &[".cpp", ".hpp", ".inc"]).into_iter().find(|candidate| {
            candidate.split('/').nth(1) == path.split('/').nth(1)
                && self.repo.read(candidate).is_ok_and(|text| text.contains(&format!("\"{token}\"")))
        });
        let hint = moved.map(|path| format!("; it may have moved to {path}")).unwrap_or_default();
        Err(Fault::entry(match here {
            Ok(_) => format!("implementation token \"{token}\" is absent from {path}{hint}"),
            Err(problem) => format!("{problem}{hint}"),
        }))
    }

    fn test(&mut self, id: &str, state: Reviewed, row: &Map<String, Value>) -> std::result::Result<Option<String>, Fault> {
        let Some(path) = Self::text(row, "test") else {
            if state == Reviewed::Verified {
                return Err(Fault::test("a verified entry needs a test, a test token and a test target"));
            }
            return match TEST_FIELDS.iter().any(|field| row.contains_key(*field)) {
                true => Err(Fault::test("its test evidence is incomplete")),
                false => Ok(None),
            };
        };
        if state == Reviewed::Verified && Self::text(row, "test_token").is_none() {
            return Err(Fault::test("a verified entry needs a test, a test token and a test target"));
        }
        if !path.starts_with("tests/") {
            return Err(Fault::test(format!("{path} is not a test source")));
        }
        let token = Self::text(row, "test_token").unwrap_or(self.names[id]);
        let text = self.repo.read(path).map_err(Fault::test)?;
        if !text.contains(token) {
            return Err(Fault::test(format!("test token \"{token}\" is absent from {path}")));
        }
        if token.starts_with("test_") && re(&format!(r"\b{}\s*\(", regex::escape(token))).find_iter(&text).count() < 2 {
            return Err(Fault::test(format!("{path} defines {token} but never calls it")));
        }
        let target = Self::text(row, "test_target").unwrap_or_default();
        if !self.targets.get(target).is_some_and(|sources| sources.contains(path)) {
            return Err(Fault::test(format!("{path} is not compiled into the CTest target \"{target}\"")));
        }
        let shared = row.contains_key("shared_test");
        let key = (target.to_string(), token.to_string());
        match self.used.get(&key) {
            Some((other, other_shared)) if !(shared && *other_shared) => {
                Err(Fault::test(format!("it reuses the test evidence of {other}; mark both shared_test if that is right")))
            }
            _ => {
                self.used.insert(key, (id.to_string(), shared));
                Ok(Some(target.to_string()))
            }
        }
    }
}

/// Reads the reviewed entries. A malformed file is an error; a problem with
/// one entry is reported and the entry loses only what the problem affects.
pub fn load(repo: &Repo, items: &[Item], targets: &Targets) -> Result<(BTreeMap<String, Entry>, Vec<Problem>)> {
    let raw: Value = serde_json::from_str(&repo.read(PATH)?).map_err(|e| format!("cannot load {PATH}: {e}"))?;
    let root = raw.as_object().filter(|root| root.get("schema").is_some_and(|s| s.as_u64() == Some(1)));
    let rows = root.and_then(|root| root.get("entries")).and_then(Value::as_array);
    let (Some(root), Some(rows)) = (root, rows) else {
        return Err(format!("{PATH} requires schema 1 and an entries array"));
    };
    if let Some(unknown) = root.keys().find(|k| !["schema", "scope", "entries", "exclusions"].contains(&k.as_str())) {
        return Err(format!("{PATH} has an unknown field {unknown}"));
    }
    let names: BTreeMap<_, _> = items.iter().map(|item| (item.id.as_str(), item.name.as_str())).collect();

    let mut excluded = BTreeSet::new();
    let exclusions = match root.get("exclusions") {
        None => &[][..],
        Some(value) => value.as_array().ok_or("exclusions must be an array")?.as_slice(),
    };
    for row in exclusions {
        let id = row["id"].as_str().ok_or("an exclusion has no identifier")?;
        if names.contains_key(id) || !excluded.insert(id) {
            return Err(format!("{id} is excluded twice or is also listed"));
        }
        let (path, token) = (row["source"].as_str().unwrap_or_default(), row["token"].as_str().unwrap_or_default());
        let known = matches!(row["kind"].as_str(), Some("reserved" | "unsupported" | "host_extension"));
        if !known || token.is_empty() || !repo.read(path)?.contains(token) {
            return Err(format!("the exclusion of {id} no longer matches the source"));
        }
    }

    let mut checker = Checker { repo, names, targets, used: BTreeMap::new() };
    let mut entries = BTreeMap::new();
    let mut problems = Vec::new();
    for row in rows {
        let (Some(row), Some(id)) = (row.as_object(), row["id"].as_str()) else {
            problems.push(Problem::error("invalid_manifest_entry", None, "an entry has no identifier"));
            continue;
        };
        if entries.contains_key(id) {
            problems.push(Problem::error("duplicate_identifier", Some(id), "it is classified twice"));
            continue;
        }
        if !checker.names.contains_key(id) {
            problems.push(Problem::error("unknown_operation", Some(id), "no such operation is listed any more"));
            continue;
        }
        let state = match checker.implementation(id, row) {
            Ok(state) => state,
            Err(fault) => {
                problems.push(Problem::error(fault.kind, Some(id), fault.detail));
                continue;
            }
        };
        let entry = match checker.test(id, state, row) {
            Ok(target) => Entry { state, target, fields: row.clone() },
            Err(fault) => {
                problems.push(Problem::error(fault.kind, Some(id), fault.detail));
                let mut fields = row.clone();
                fields.retain(|field, _| !TEST_FIELDS.contains(&field.as_str()));
                let state = if state == Reviewed::Verified { Reviewed::ImplementedUnverified } else { state };
                Entry { state, target: None, fields }
            }
        };
        entries.insert(id.to_string(), entry);
    }
    Ok((entries, problems))
}
