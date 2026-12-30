//! Which tests name an operation, and how those tests did in CI.

use crate::inventory::{Area, Item};
use crate::manifest::Targets;
use crate::model::Problem;
use crate::repo::{re, Repo};
use crate::Result;
use serde_json::Value;
use std::collections::{BTreeMap, BTreeSet};

pub const PLATFORMS: [&str; 2] = ["linux", "windows"];

/// Ordered from best to worst; repeated cases keep the worst.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Outcome {
    Passed,
    NotRun,
    Timeout,
    Failed,
}

impl Outcome {
    pub fn id(self) -> &'static str {
        ["passed", "not_run", "timeout", "failed"][self as usize]
    }

    pub fn parse(text: &str) -> Option<Self> {
        [Self::Passed, Self::NotRun, Self::Timeout, Self::Failed].into_iter().find(|o| o.id() == text)
    }
}

/// KeQuerySystemTime -> ke_query_system_time, the way tests are named.
pub fn snake(name: &str) -> String {
    let text = re("([a-z0-9])([A-Z])").replace_all(name.trim_matches('_'), "${1}_${2}").to_string();
    re("([A-Z]+)([A-Z][a-z])").replace_all(&text, "${1}_${2}").to_lowercase()
}

struct Spellings {
    words: BTreeSet<String>,
    literals: BTreeSet<String>,
    qualified: BTreeSet<String>,
}

impl Spellings {
    fn new(text: &str) -> Self {
        let all = |pattern: &str| re(pattern).captures_iter(text).map(|m| m[1].to_string()).collect();
        Self {
            words: all(r"\b([A-Za-z_]\w*)\b"),
            literals: all(r#""([^"\n]{1,64})""#),
            qualified: all(r"\b((?:ControlFlowOpcode|Type3Opcode|PacketType)::\w+)"),
        }
    }

    /// Whether the test names this operation in a way only it would be named.
    fn name(&self, item: &Item) -> bool {
        let starting = |prefix: String| {
            self.words.range(prefix.clone()..).take_while(|word| word.starts_with(&prefix)).cloned().collect::<Vec<_>>()
        };
        match item.area {
            Area::Kernel | Area::Xam => {
                self.words.contains(&item.name) || !starting(format!("test_{}", snake(&item.name))).is_empty()
            }
            Area::Ppc => {
                let smoke = format!("smoke_{}", item.name);
                // Table-driven tests call their cases "test_<name>_<what>".
                let case = format!("test_{}", item.name);
                let cases = self.literals.range(case.clone()..).take_while(|text| text.starts_with(&case));
                self.literals.contains(&item.name)
                    || cases.into_iter().any(|text| matches!(text.as_bytes().get(case.len()), None | Some(b'_')))
                    || starting(smoke.clone()).iter().any(|w| w.trim_end_matches(|c: char| c.is_ascii_digit()) == smoke)
            }
            Area::Shader if item.id.starts_with("shader:control:") => {
                self.qualified.contains(&format!("ControlFlowOpcode::{}", item.name))
            }
            Area::Pm4 if item.id.starts_with("pm4:type3:") => {
                self.qualified.contains(&format!("Type3Opcode::{}", item.name))
            }
            Area::Pm4 => {
                self.qualified.contains(&format!("PacketType::{}", item.name))
                    || self.words.contains(&format!("make_packet_{}", item.name.to_lowercase()))
            }
            // Numbered shader forms have no reliable spelling; only a tag counts.
            Area::Shader => false,
        }
    }
}

/// `dir`/`path` without any `..` steps.
fn resolve(dir: &str, path: &str) -> String {
    let mut parts: Vec<_> = dir.split('/').collect();
    for part in path.split('/') {
        match part {
            ".." => _ = parts.pop(),
            _ => parts.push(part),
        }
    }
    parts.join("/")
}

/// Operation -> CTest targets whose sources name it, either directly or with a
/// `coverage-evidence: <id>` comment.
pub fn discover(repo: &Repo, items: &[Item], targets: &Targets) -> (BTreeMap<String, BTreeSet<String>>, Vec<Problem>) {
    let mut owners: BTreeMap<&str, BTreeSet<&str>> = BTreeMap::new();
    for (target, sources) in targets {
        for source in sources {
            owners.entry(source).or_default().insert(target);
        }
    }
    let known: BTreeSet<_> = items.iter().map(|item| item.id.as_str()).collect();
    let mut found: BTreeMap<String, BTreeSet<String>> = BTreeMap::new();
    let mut problems = Vec::new();
    for (path, targets) in owners {
        let Ok(mut text) = repo.read(path) else { continue };
        // Test cases kept in a table next to the test count as part of it.
        let dir = path.rsplit_once('/').map_or("", |(dir, _)| dir);
        let tables: Vec<_> = re(r#"(?m)^\s*#include "([^"]+\.inc)""#)
            .captures_iter(&text)
            .filter_map(|m| repo.read(&resolve(dir, &m[1])).ok())
            .collect();
        tables.iter().for_each(|table| text.push_str(table));
        let mut named = BTreeSet::new();
        for m in re(r"coverage-evidence:\s*([a-z0-9]+:[\w:.]+)").captures_iter(&text) {
            if known.contains(&m[1]) {
                named.insert(m[1].to_string());
            } else {
                let detail = format!("{path} says it tests this, but no such operation is listed");
                problems.push(Problem::error("broken_test_reference", Some(&m[1]), detail));
            }
        }
        let spellings = Spellings::new(&text);
        named.extend(items.iter().filter(|i| !i.source.is_empty() && spellings.name(i)).map(|i| i.id.clone()));
        for id in named {
            found.entry(id).or_default().extend(targets.iter().map(|t| t.to_string()));
        }
    }
    (found, problems)
}

/// Test name -> outcome from a CTest `--output-junit` report.
pub fn parse_junit(text: &str) -> Result<BTreeMap<String, Outcome>> {
    let report = roxmltree::Document::parse(text).map_err(|e| format!("CTest report is not valid XML: {e}"))?;
    let mut results = BTreeMap::new();
    for case in report.descendants().filter(|node| node.has_tag_name("testcase")) {
        let Some(name) = case.attribute("name") else { continue };
        let child = |tag: &str| case.children().find(|node| node.has_tag_name(tag));
        let outcome = if let Some(failure) = child("failure").or_else(|| child("error")) {
            let message = format!("{}{}", failure.attribute("message").unwrap_or(""), failure.text().unwrap_or(""));
            if message.to_lowercase().contains("timeout") { Outcome::Timeout } else { Outcome::Failed }
        } else if child("skipped").is_some() || matches!(case.attribute("status"), Some("notrun" | "disabled")) {
            Outcome::NotRun
        } else {
            Outcome::Passed
        };
        keep_worst(&mut results, name, outcome);
    }
    if results.is_empty() {
        return Err("CTest report has no test cases".into());
    }
    Ok(results)
}

/// Test name -> outcome from the text CTest prints, as found in a job log.
pub fn parse_ctest_log(text: &str) -> BTreeMap<String, Outcome> {
    let text = re(r"\x1b\[[0-9;]*[A-Za-z]").replace_all(text, "");
    let line = re(r"Test\s+#\d+:\s+(\S+)\s+\.*\s*(?:\*\*\*)?(Passed|Failed|Timeout|Not Run|Skipped|Disabled|\w+)");
    let mut results = BTreeMap::new();
    for m in line.captures_iter(&text) {
        let outcome = match &m[2] {
            "Passed" => Outcome::Passed,
            "Timeout" => Outcome::Timeout,
            "Not Run" | "Skipped" | "Disabled" => Outcome::NotRun,
            _ => Outcome::Failed,
        };
        keep_worst(&mut results, &m[1], outcome);
    }
    results
}

fn keep_worst(results: &mut BTreeMap<String, Outcome>, name: &str, outcome: Outcome) {
    let kept = results.entry(name.to_string()).or_insert(outcome);
    *kept = (*kept).max(outcome);
}

/// The CI run one platform's results came from.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Run {
    pub commit: String,
    pub url: String,
}

/// Test results from CI, per platform.
#[derive(Clone, Debug, Default)]
pub struct Results {
    pub tests: BTreeMap<String, BTreeMap<&'static str, Outcome>>,
    pub runs: BTreeMap<&'static str, Run>,
}

impl Results {
    /// Takes each platform from `fresh`, or from `prior` (an earlier published
    /// `inventory.json`) when CI had nothing to read. Missing results are
    /// never turned into passes.
    pub fn resolve(fresh: Option<&Value>, prior: Option<&Value>) -> (Self, Vec<Problem>) {
        let (mut results, mut problems) = (Self::default(), Vec::new());
        let run = |value: &Value| Run {
            commit: value["commit"].as_str().unwrap_or_default().into(),
            url: value["url"].as_str().unwrap_or_default().into(),
        };
        for platform in PLATFORMS {
            let report = fresh.map(|data| &data["platforms"][platform]).filter(|report| report.is_object());
            if let Some(tests) = report.and_then(|r| r["tests"].as_object()).filter(|tests| !tests.is_empty()) {
                results.runs.insert(platform, run(report.unwrap()));
                for (name, outcome) in tests {
                    let outcome = outcome.as_str().and_then(Outcome::parse).unwrap_or(Outcome::Failed);
                    results.tests.entry(name.clone()).or_default().insert(platform, outcome);
                }
                continue;
            }
            if let Some(report) = report {
                let why = report["unavailable"].as_str().unwrap_or("the run reported no CTest results");
                problems.push(Problem::warning("ci_unavailable", None, format!("{platform}: {why}")));
            }
            let Some(prior) = prior.filter(|prior| prior["ci"][platform].is_object()) else { continue };
            results.runs.insert(platform, run(&prior["ci"][platform]));
            for (name, outcomes) in prior["test_results"].as_object().into_iter().flatten() {
                if let Some(outcome) = outcomes[platform].as_str().and_then(Outcome::parse) {
                    results.tests.entry(name.clone()).or_default().insert(platform, outcome);
                }
            }
        }
        (results, problems)
    }

    /// A target counts as passing when it passed somewhere and did not fail,
    /// time out or get skipped anywhere. The error is (problem kind, detail).
    pub fn passing(&self, target: &str) -> std::result::Result<(), (&'static str, String)> {
        let Some(outcomes) = self.tests.get(target).filter(|outcomes| !outcomes.is_empty()) else {
            return Err(("ci_missing", format!("CI has no result for {target}")));
        };
        let bad: Vec<_> = outcomes.iter().filter(|(_, outcome)| **outcome != Outcome::Passed).collect();
        if bad.is_empty() {
            return Ok(());
        }
        let kind = if bad.iter().all(|(_, o)| **o == Outcome::NotRun) { "ci_not_run" } else { "ci_failed" };
        let detail: Vec<_> = bad.iter().map(|(platform, o)| format!("{} on {platform}", o.id().replace('_', " "))).collect();
        Err((kind, format!("{target} {}", detail.join(", "))))
    }
}

/// (tests, failed, skipped) in a CTest report, for the CI gate.
pub fn count_junit(text: &str) -> Result<(usize, usize, usize)> {
    let results = parse_junit(text)?;
    let count = |wanted: &[Outcome]| results.values().filter(|o| wanted.contains(o)).count();
    Ok((results.len(), count(&[Outcome::Failed, Outcome::Timeout]), count(&[Outcome::NotRun])))
}
