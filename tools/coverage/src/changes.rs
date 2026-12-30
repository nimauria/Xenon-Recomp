//! What changed between an earlier published `inventory.json` and now.

use crate::model::State;
use serde_json::Value;
use std::collections::{BTreeMap, BTreeSet};

#[derive(Debug, Default, PartialEq)]
pub struct Changes {
    pub added: Vec<String>,
    pub removed: Vec<String>,
    /// (old, new) identifiers with the same ordinal, bit pattern or value.
    pub renamed: Vec<(String, String)>,
    /// (identifier, old state, new state), improvements and regressions apart.
    pub better: Vec<(String, String, String)>,
    pub worse: Vec<(String, String, String)>,
    /// Same state, but found in another file or by another handler.
    pub moved: Vec<String>,
    pub new_problems: Vec<String>,
    pub solved_problems: Vec<String>,
}

fn text(value: &Value, field: &str) -> String {
    value[field].as_str().unwrap_or_default().to_string()
}

fn index(snapshot: &Value) -> BTreeMap<String, &Value> {
    snapshot["operations"].as_array().into_iter().flatten().map(|row| (text(row, "id"), row)).collect()
}

fn problems(snapshot: &Value) -> BTreeSet<String> {
    let line = |p: &Value| match p["id"].as_str() {
        Some(id) => format!("{id}: {}", text(p, "detail")),
        None => text(p, "detail"),
    };
    // Which commit CI last ran on changes every time and is not news.
    let rows = snapshot["problems"].as_array().into_iter().flatten();
    rows.filter(|p| p["kind"] != "ci_stale").map(line).collect()
}

fn rank(state: &str) -> usize {
    State::ALL.iter().position(|s| s.id() == state).unwrap_or(State::ALL.len())
}

impl Changes {
    pub fn between(old: &Value, new: &Value) -> Self {
        let (before, after) = (index(old), index(new));
        let mut changes = Self {
            added: after.keys().filter(|id| !before.contains_key(*id)).cloned().collect(),
            removed: before.keys().filter(|id| !after.contains_key(*id)).cloned().collect(),
            ..Self::default()
        };
        let key = |row: &Value| (text(row, "area"), text(row, "key"));
        let arrivals: BTreeMap<_, _> = changes.added.iter().map(|id| (key(after[id]), id.clone())).collect();
        for id in &changes.removed {
            if let Some(new_id) = arrivals.get(&key(before[id])) {
                changes.renamed.push((id.clone(), new_id.clone()));
            }
        }
        for (from, to) in &changes.renamed {
            changes.removed.retain(|id| id != from);
            changes.added.retain(|id| id != to);
        }
        let same = after.keys().filter(|id| before.contains_key(*id)).map(|id| (id.clone(), id.clone()));
        let pairs: Vec<_> = same.chain(changes.renamed.iter().cloned()).collect();
        for (from, to) in pairs {
            let (row, now) = (before[&from], after[&to]);
            let (was, is) = (text(row, "state"), text(now, "state"));
            if was != is {
                let list = if rank(&is) < rank(&was) { &mut changes.better } else { &mut changes.worse };
                list.push((to, was, is));
            } else if text(row, "source") != text(now, "source") || text(row, "found") != text(now, "found") {
                changes.moved.push(to);
            }
        }
        // An export that starts being registered gets a new identifier; that is
        // progress, not a rename.
        changes.renamed.retain(|(from, to)| from.rsplit(':').next() != to.rsplit(':').next());
        let (old, new) = (problems(old), problems(new));
        changes.new_problems = new.difference(&old).cloned().collect();
        changes.solved_problems = old.difference(&new).cloned().collect();
        changes
    }

    pub fn is_empty(&self) -> bool {
        *self == Self::default()
    }

    pub fn markdown(&self) -> String {
        const LIMIT: usize = 40;
        if self.is_empty() {
            return "Nothing changed since the last published coverage.\n".into();
        }
        let mut out = String::new();
        let mut section = |title: &str, lines: Vec<String>| {
            if lines.is_empty() {
                return;
            }
            out += &format!("### {title} ({})\n\n", lines.len());
            lines.iter().take(LIMIT).for_each(|line| out += &format!("- {line}\n"));
            if lines.len() > LIMIT {
                out += &format!("- and {} more\n", lines.len() - LIMIT);
            }
            out.push('\n');
        };
        let ids = |list: &[String]| list.iter().map(|id| format!("`{id}`")).collect::<Vec<_>>();
        let states = |list: &[(String, String, String)]| {
            list.iter().map(|(id, was, is)| format!("`{id}`: {was} → {is}")).collect::<Vec<_>>()
        };
        section("Got worse", states(&self.worse));
        section("Got better", states(&self.better));
        section("New problems", self.new_problems.clone());
        section("Solved problems", self.solved_problems.clone());
        section("Newly listed", ids(&self.added));
        section("No longer listed", ids(&self.removed));
        section("Renamed", self.renamed.iter().map(|(from, to)| format!("`{from}` → `{to}`")).collect());
        section("Implementation moved", ids(&self.moved));
        out
    }
}
