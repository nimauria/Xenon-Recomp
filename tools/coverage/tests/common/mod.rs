#![allow(dead_code)]

use serde_json::{json, Map, Value};
use std::path::PathBuf;
use std::sync::OnceLock;
use xenon_coverage::model::{Model, Row, Scan};
use xenon_coverage::repo::Repo;

pub const COMMIT: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
pub const OTHER: &str = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

pub fn repo() -> Repo {
    Repo::new(PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../.."))
}

/// The repository with one file changed.
pub fn repo_with(path: &str, change: impl Fn(&str) -> String) -> Repo {
    let mut repo = repo();
    let before = repo.read(path).unwrap();
    let after = change(&before);
    assert_ne!(before, after, "the change to {path} did nothing");
    repo.overlay.insert(path.into(), after);
    repo
}

pub fn scan() -> &'static Scan {
    static SCAN: OnceLock<Scan> = OnceLock::new();
    SCAN.get_or_init(|| Scan::new(&repo()).unwrap())
}

/// CI results in which every test passed on both platforms, then `change`d.
pub fn ci(commit: &str, change: impl Fn(&mut Map<String, Value>, &str)) -> Value {
    let mut platforms = Map::new();
    for platform in ["linux", "windows"] {
        let mut tests: Map<_, _> = scan().targets.keys().map(|name| (name.clone(), json!("passed"))).collect();
        change(&mut tests, platform);
        platforms.insert(platform.into(), json!({"commit": commit, "url": "https://example.test/run", "tests": tests}));
    }
    json!({"schema": 1, "platforms": platforms})
}

pub fn passing() -> Value {
    ci(COMMIT, |_, _| {})
}

pub fn model() -> Model {
    scan().apply(COMMIT, Some(&passing()), None)
}

pub fn row<'a>(model: &'a Model, id: &str) -> &'a Row {
    model.rows.iter().find(|row| row.item.id == id).unwrap_or_else(|| panic!("{id} is not listed"))
}

pub fn data(model: &Model) -> Value {
    serde_json::from_str(&model.json()).unwrap()
}
