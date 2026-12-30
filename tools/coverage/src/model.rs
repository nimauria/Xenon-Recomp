//! One state per operation, from the source scan, the reviews and CI.

use crate::evidence::{self, Results};
use crate::inventory::{self, Area, Item};
use crate::manifest::{self, Entry, Reviewed, Targets};
use crate::repo::Repo;
use crate::signals::{self, Kind, Signal};
use crate::Result;
use serde_json::{json, Map, Value};
use std::collections::BTreeMap;

#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Problem {
    /// "error" fails CI; "warning" is only reported.
    pub severity: &'static str,
    pub kind: &'static str,
    pub id: Option<String>,
    pub detail: String,
}

impl Problem {
    pub fn error(kind: &'static str, id: Option<&str>, detail: impl Into<String>) -> Self {
        Self { severity: "error", kind, id: id.map(Into::into), detail: detail.into() }
    }

    pub fn warning(kind: &'static str, id: Option<&str>, detail: impl Into<String>) -> Self {
        Self { severity: "warning", ..Self::error(kind, id, detail) }
    }
}

impl std::fmt::Display for Problem {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        match &self.id {
            Some(id) => write!(f, "{id}: {}", self.detail),
            None => write!(f, "{}", self.detail),
        }
    }
}

/// Ordered from most to least proven.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum State {
    /// A person checked that a passing test proves the behaviour.
    Verified,
    /// Implemented, and a test that passed in CI names it.
    Tested,
    /// Implemented; no passing test is known to name it.
    Implemented,
    Partial,
    Stub,
    Missing,
}

impl State {
    pub const ALL: [State; 6] =
        [Self::Verified, Self::Tested, Self::Implemented, Self::Partial, Self::Stub, Self::Missing];

    pub fn id(self) -> &'static str {
        ["verified", "tested", "implemented", "partial", "stub", "missing"][self as usize]
    }

    pub fn label(self) -> &'static str {
        ["Verified", "Tested", "Implemented", "Partial", "Stub", "Missing"][self as usize]
    }

    pub fn meaning(self) -> &'static str {
        [
            "a person checked that a passing test proves what it does",
            "implemented, and a test that passed in CI names it",
            "implemented, but no passing test is known to name it",
            "works with a known limitation",
            "only pretends to work",
            "not implemented",
        ][self as usize]
    }

    /// Whether games get the real behaviour.
    pub fn works(self) -> bool {
        self <= Self::Implemented
    }
}

#[derive(Clone, Debug)]
pub struct Row {
    pub item: Item,
    pub signal: Signal,
    pub state: State,
    pub review: Option<Entry>,
    /// CTest targets whose sources name the operation.
    pub tests: Vec<String>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Counts([usize; 6]);

impl Counts {
    pub fn of<'a>(rows: impl IntoIterator<Item = &'a Row>) -> Self {
        let mut counts = Self::default();
        rows.into_iter().for_each(|row| counts.0[row.state as usize] += 1);
        counts
    }

    pub fn get(&self, state: State) -> usize {
        self.0[state as usize]
    }

    pub fn total(&self) -> usize {
        self.0.iter().sum()
    }

    pub fn working(&self) -> usize {
        State::ALL.into_iter().filter(|s| s.works()).map(|s| self.get(s)).sum()
    }

    pub fn percent(&self, part: usize) -> String {
        match self.total() {
            0 => "n/a".into(),
            total => format!("{:.1}%", 100.0 * part as f64 / total as f64),
        }
    }

    pub fn json(&self) -> Value {
        let mut map = Map::new();
        map.insert("total".into(), json!(self.total()));
        map.insert("working".into(), json!(self.working()));
        State::ALL.into_iter().for_each(|s| drop(map.insert(s.id().into(), json!(self.get(s)))));
        Value::Object(map)
    }
}

#[derive(Clone, Debug)]
pub struct Model {
    pub commit: String,
    pub rows: Vec<Row>,
    pub results: Results,
    pub problems: Vec<Problem>,
}

/// Everything read from the repository. Applying different CI results to one
/// scan is cheap.
pub struct Scan {
    pub items: Vec<Item>,
    pub signals: BTreeMap<String, Signal>,
    pub targets: Targets,
    pub entries: BTreeMap<String, Entry>,
    tests: BTreeMap<String, Vec<String>>,
    problems: Vec<Problem>,
}

impl Scan {
    pub fn new(repo: &Repo) -> Result<Self> {
        let items = inventory::list(repo)?;
        let signals = signals::scan(repo, &items)?;
        let targets = manifest::ctest_targets(repo)?;
        let (entries, mut problems) = manifest::load(repo, &items, &targets)?;
        let (tests, tag_problems) = evidence::discover(repo, &items, &targets);
        problems.extend(tag_problems);
        for (id, entry) in &entries {
            let signal = &signals[id];
            let claims_work = matches!(entry.state, Reviewed::Verified | Reviewed::ImplementedUnverified);
            if claims_work != (signal.kind == Kind::Implemented)
                && (claims_work || entry.state == Reviewed::Unimplemented)
            {
                let detail = format!("reviewed as {}, but the source scan says: {}", entry.state.id(), signal.detail);
                problems.push(Problem::warning("classification_conflict", Some(id), detail));
            }
        }
        let tests = tests.into_iter().map(|(id, targets)| (id, targets.into_iter().collect())).collect();
        Ok(Self { items, signals, targets, entries, tests, problems })
    }

    /// Combines the scan with CI results. `fresh` is what `collect` wrote and
    /// `prior` an earlier `inventory.json`.
    pub fn apply(&self, commit: &str, fresh: Option<&Value>, prior: Option<&Value>) -> Model {
        let (results, ci_problems) = Results::resolve(fresh, prior);
        let mut problems = self.problems.clone();
        problems.extend(ci_problems);
        if results.runs.is_empty() {
            let detail = "no CI results were available, so nothing can be shown as tested or verified";
            problems.push(Problem::warning("ci_missing", None, detail));
        }
        for (platform, run) in results.runs.iter().filter(|(_, run)| run.commit != commit) {
            let detail = format!("{platform} test results are from {}, not {}", short(&run.commit), short(commit));
            problems.push(Problem::warning("ci_stale", None, detail));
        }

        let mut rows = Vec::with_capacity(self.items.len());
        for item in &self.items {
            let (signal, review) = (&self.signals[&item.id], self.entries.get(&item.id));
            let tests = self.tests.get(&item.id).cloned().unwrap_or_default();
            // A review always outranks the scan.
            let state = match review.map(|entry| entry.state) {
                Some(Reviewed::Verified) => {
                    let target = review.and_then(|entry| entry.target.as_deref()).unwrap_or_default();
                    match results.passing(target) {
                        Ok(()) => State::Verified,
                        Err((kind, detail)) => {
                            if !results.runs.is_empty() {
                                let detail = format!("{detail}; shown as implemented until it passes");
                                problems.push(Problem::warning(kind, Some(&item.id), detail));
                            }
                            State::Implemented
                        }
                    }
                }
                Some(Reviewed::ImplementedUnverified) => State::Implemented,
                Some(Reviewed::Partial) => State::Partial,
                Some(Reviewed::Stub) => State::Stub,
                Some(Reviewed::Unimplemented) => State::Missing,
                None => match signal.kind {
                    Kind::Implemented if tests.iter().any(|t| results.passing(t).is_ok()) => State::Tested,
                    Kind::Implemented => State::Implemented,
                    Kind::Partial => State::Partial,
                    Kind::Stub => State::Stub,
                    Kind::Missing => State::Missing,
                },
            };
            rows.push(Row { item: item.clone(), signal: signal.clone(), state, review: review.cloned(), tests });
        }
        problems.sort();
        Model { commit: commit.into(), rows, results, problems }
    }
}

pub fn short(commit: &str) -> &str {
    match commit.get(..12) {
        Some(short) => short,
        None if commit.is_empty() => "an unknown revision",
        None => commit,
    }
}

impl Model {
    pub fn area(&self, area: Area) -> impl Iterator<Item = &Row> + Clone {
        self.rows.iter().filter(move |row| row.item.area == area)
    }

    /// The area's rows by group, largest group first.
    pub fn groups(&self, area: Area) -> Vec<(&str, Vec<&Row>)> {
        let mut groups: BTreeMap<&str, Vec<&Row>> = BTreeMap::new();
        self.area(area).for_each(|row| groups.entry(&row.item.group).or_default().push(row));
        let mut groups: Vec<_> = groups.into_iter().collect();
        groups.sort_by_key(|(name, rows)| (std::cmp::Reverse(rows.len()), *name));
        groups
    }

    /// Tested operations nobody has reviewed: the easiest to turn into verified.
    pub fn ready_for_review(&self) -> impl Iterator<Item = &Row> {
        self.rows.iter().filter(|row| row.state == State::Tested)
    }

    pub fn errors(&self) -> impl Iterator<Item = &Problem> {
        self.problems.iter().filter(|problem| problem.severity == "error")
    }

    /// The machine-readable result, one operation per line.
    pub fn json(&self) -> String {
        let used: std::collections::BTreeSet<_> = self
            .rows
            .iter()
            .flat_map(|row| row.tests.iter().chain(row.review.iter().filter_map(|entry| entry.target.as_ref())))
            .collect();
        let results: Map<_, _> = self
            .results
            .tests
            .iter()
            .filter(|(name, _)| used.contains(name))
            .map(|(name, outcomes)| (name.clone(), outcomes.iter().map(|(p, o)| (p.to_string(), json!(o.id()))).collect()))
            .collect();
        let ci: Map<_, _> = self
            .results
            .runs
            .iter()
            .map(|(platform, run)| (platform.to_string(), json!({"commit": run.commit, "url": run.url})))
            .collect();
        let areas: Map<_, _> =
            Area::ALL.iter().map(|area| (area.id().to_string(), Counts::of(self.area(*area)).json())).collect();
        let problems: Vec<_> = self
            .problems
            .iter()
            .map(|p| json!({"severity": p.severity, "kind": p.kind, "id": p.id, "detail": p.detail}))
            .collect();
        let head = json!({
            "schema": 2,
            "commit": self.commit,
            "ci": ci,
            "areas": areas,
            "problems": problems,
            "test_results": results,
        });
        let head = serde_json::to_string_pretty(&head).expect("plain JSON");
        let rows: Vec<_> = self.rows.iter().map(|row| format!("    {}", row.json())).collect();
        format!("{},\n  \"operations\": [\n{}\n  ]\n}}\n", head.strip_suffix("\n}").unwrap_or(&head), rows.join(",\n"))
    }
}

impl Row {
    pub fn json(&self) -> Value {
        let mut row = json!({
            "id": self.item.id,
            "area": self.item.area.id(),
            "group": self.item.group,
            "name": self.item.name,
            "key": self.item.key,
            "state": self.state.id(),
            "found": self.signal.detail,
        });
        if !self.item.source.is_empty() {
            row["source"] = json!(self.item.source);
        }
        if !self.tests.is_empty() {
            row["tests"] = json!(self.tests);
        }
        if let Some(entry) = &self.review {
            let mut review = entry.fields.clone();
            review.remove("id");
            review.insert("state".into(), json!(entry.state.id()));
            row["review"] = Value::Object(review);
        }
        row
    }
}
