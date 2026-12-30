//! GitHub Actions results (with a stand-in for GitHub) and publishing (with
//! real git repositories).

mod common;
use common::{COMMIT, OTHER};
use serde_json::{json, Value};
use std::cell::RefCell;
use std::io::{Cursor, Write};
use std::path::{Path, PathBuf};
use std::process::Command;
use xenon_coverage::github::{self, Api, Clock, Gate};
use xenon_coverage::publish::{publish, Git};
use xenon_coverage::report::FILES;

struct FakeGitHub {
    runs: Vec<(&'static str, Value)>,
    artifacts: Vec<(u64, &'static str, Vec<u8>)>,
    job: Value,
    asked: RefCell<Vec<String>>,
}

fn run(id: u64, sha: &str, status: &str, conclusion: &str) -> Value {
    json!({"id": id, "head_sha": sha, "head_branch": "dev", "event": "push", "status": status,
           "conclusion": conclusion, "html_url": format!("https://example.test/{id}")})
}

fn github(runs: Vec<(&'static str, Value)>) -> FakeGitHub {
    FakeGitHub { runs, artifacts: vec![], job: json!("success"), asked: RefCell::default() }
}

impl Api for FakeGitHub {
    fn json(&self, path: &str) -> Result<Value, String> {
        self.asked.borrow_mut().push(path.into());
        if let Some((workflow, _)) = self.runs.iter().find(|(w, _)| path.contains(&format!("/workflows/{w}/"))) {
            // Filters are ignored here on purpose; the caller has to check.
            let runs: Vec<_> = self.runs.iter().filter(|(w, _)| w == workflow).map(|(_, run)| run.clone()).collect();
            return Ok(json!({"workflow_runs": runs}));
        }
        if path.contains("/workflows/") {
            return Ok(json!({"workflow_runs": []}));
        }
        let id: u64 = path.split("/runs/").nth(1).unwrap().split('/').next().unwrap().parse().unwrap();
        if path.contains("/artifacts") {
            let found = self.artifacts.iter().filter(|a| a.0 == id);
            return Ok(json!({"artifacts": found.map(|a| json!({"id": a.0, "name": a.1})).collect::<Vec<_>>()}));
        }
        let name = self.runs.iter().find(|(_, run)| run["id"] == id).unwrap().0.trim_end_matches(".yml");
        Ok(json!({"jobs": [{"id": id * 10, "name": name, "conclusion": self.job}]}))
    }

    fn bytes(&self, path: &str) -> Result<Vec<u8>, String> {
        if let Some(rest) = path.split("/artifacts/").nth(1) {
            let id: u64 = rest.trim_end_matches("/zip").parse().unwrap();
            return Ok(self.artifacts.iter().find(|a| a.0 == id).unwrap().2.clone());
        }
        Ok(b"1/1 Test #1: xenon_a ....   Passed 0.1 sec\n".to_vec())
    }
}

#[derive(Default)]
struct FakeClock {
    now: u64,
    slept: u64,
}

impl Clock for FakeClock {
    fn seconds(&mut self) -> u64 {
        self.now
    }
    fn sleep(&mut self, seconds: u64) {
        self.now += seconds;
        self.slept += 1;
    }
}

fn zipped(name: &str, text: &str) -> Vec<u8> {
    let mut archive = zip::ZipWriter::new(Cursor::new(Vec::new()));
    archive.start_file(name, zip::write::SimpleFileOptions::default()).unwrap();
    archive.write_all(text.as_bytes()).unwrap();
    archive.finish().unwrap().into_inner()
}

const FAILED: &str = r#"<testsuite><testcase name="xenon_a"><failure message="x"/></testcase></testsuite>"#;

#[test]
fn collecting_waits_then_uses_the_newest_finished_run() {
    let mut api = github(vec![
        ("linux.yml", run(5, COMMIT, "in_progress", "")),
        ("linux.yml", run(3, OTHER, "completed", "success")),
        ("linux.yml", run(4, OTHER, "completed", "success")),
        ("windows.yml", run(7, COMMIT, "completed", "failure")),
    ]);
    api.artifacts.push((7, "ctest-results-windows", zipped("ctest-results.xml", FAILED)));
    let mut clock = FakeClock::default();
    let found = github::collect(&api, "owner/repo", "dev", COMMIT, 120, &mut clock);
    assert_eq!((clock.now, clock.slept), (120, 2));
    let (linux, windows) = (&found["platforms"]["linux"], &found["platforms"]["windows"]);
    assert_eq!((&linux["commit"], &linux["url"]), (&json!(OTHER), &json!("https://example.test/4")));
    assert_eq!(linux["tests"], json!({"xenon_a": "passed"}));
    assert_eq!((&windows["commit"], &windows["tests"]), (&json!(COMMIT), &json!({"xenon_a": "failed"})));
}

#[test]
fn finished_runs_are_not_waited_for_and_missing_ones_are_said() {
    let api = github(vec![("linux.yml", run(1, COMMIT, "completed", "success"))]);
    let mut clock = FakeClock::default();
    let found = github::collect(&api, "owner/repo", "dev", COMMIT, 600, &mut clock);
    assert_eq!(clock.slept, 0);
    assert!(found["platforms"]["linux"]["tests"].is_object());
    assert_eq!(found["platforms"]["windows"], json!({"unavailable": "no finished run on this branch"}));
}

#[test]
fn an_unreadable_artifact_falls_back_to_the_job_log() {
    let mut api = github(vec![("linux.yml", run(1, COMMIT, "completed", "success"))]);
    for bad in [b"not a zip".to_vec(), zipped("other.txt", "x"), zipped("ctest-results.xml", "<testsuite/>")] {
        api.artifacts = vec![(1, "ctest-results-linux", bad)];
        let found = github::collect(&api, "owner/repo", "dev", COMMIT, 0, &mut FakeClock::default());
        assert_eq!(found["platforms"]["linux"]["tests"], json!({"xenon_a": "passed"}));
    }
}

#[test]
fn the_platform_gate_only_accepts_this_commits_success() {
    let gate = |status: &str, conclusion: &str, sha: &str, job: Value| {
        let mut api = github(vec![("windows.yml", run(42, sha, status, conclusion))]);
        api.job = job;
        github::platform_gate(&api, "o/r", "windows", COMMIT, "push", "dev").unwrap()
    };
    assert_eq!(gate("completed", "success", COMMIT, json!("success")), Gate::Passed);
    assert!(matches!(gate("completed", "success", OTHER, json!("success")), Gate::Pending(_)));
    assert!(matches!(gate("in_progress", "", COMMIT, json!("success")), Gate::Pending(_)));
    assert!(matches!(gate("completed", "failure", COMMIT, json!("success")), Gate::Failed(_)));
    assert!(matches!(gate("completed", "success", COMMIT, json!("skipped")), Gate::Failed(_)));
    let api = github(vec![("windows.yml", run(42, COMMIT, "completed", "success"))]);
    let other_event = github::platform_gate(&api, "o/r", "windows", COMMIT, "pull_request", "dev").unwrap();
    assert!(matches!(other_event, Gate::Pending(_)));
}

#[test]
fn both_platforms_have_to_pass_before_the_deadline() {
    let good = |platform: &'static str| (platform, run(platform.len() as u64, COMMIT, "completed", "success"));
    let require = |runs, clock: &mut FakeClock| {
        github::require_platforms(&github(runs), "o/r", COMMIT, "push", "dev", 45, clock)
    };
    let mut clock = FakeClock::default();
    assert_eq!(require(vec![good("linux.yml"), good("windows.yml")], &mut clock), Ok(()));
    assert_eq!(clock.slept, 0);
    let late = require(vec![good("linux.yml")], &mut clock).unwrap_err();
    assert!(late.contains("did not finish in time: windows") && clock.now == 45, "{late}");
    let failed = vec![good("linux.yml"), ("windows.yml", run(9, COMMIT, "completed", "cancelled"))];
    assert!(require(failed, &mut clock).unwrap_err().contains("cancelled"));
    let event = github::require_platforms(&github(vec![]), "o/r", COMMIT, "schedule", "dev", 0, &mut clock);
    assert!(event.unwrap_err().contains("unsupported event"));
}

#[test]
fn request_parts_cannot_change_the_request() {
    assert!(github::check_repository("nimauria/Xenon-Recomp").is_ok());
    for bad in ["", "owner", "a/b/c", "a/b?x", "a/b\"\nurl = \"x"] {
        assert!(github::check_repository(bad).is_err(), "{bad:?}");
    }
    let api = github(vec![]);
    let _ = github::platform_gate(&api, "o/r", "linux", COMMIT, "push", "a&b=c\"\n");
    assert!(api.asked.borrow()[0].contains("branch=a%26b%3Dc%22%0A"));
}

/// A repository with an `origin`, both removed afterwards.
struct Sandbox {
    root: PathBuf,
    git: Git,
}

impl Sandbox {
    fn new(name: &str) -> Self {
        let root = std::env::temp_dir().join(format!("xenon-coverage-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join("work")).unwrap();
        git(&root, &["init", "--quiet", "--bare", "origin.git"]);
        let work = root.join("work");
        git(&work, &["init", "--quiet", "-b", "dev"]);
        git(&work, &["remote", "add", "origin", root.join("origin.git").to_str().unwrap()]);
        let box_ = Sandbox { root, git: Git { dir: work } };
        box_.commit("one");
        git(&box_.git.dir, &["push", "--quiet", "origin", "dev"]);
        box_
    }

    fn commit(&self, text: &str) -> String {
        std::fs::write(self.git.dir.join("source.txt"), text).unwrap();
        git(&self.git.dir, &["add", "."]);
        git(&self.git.dir, &["commit", "--quiet", "-m", text]);
        git(&self.git.dir, &["rev-parse", "HEAD"])
    }

    /// Generated files that say they were measured at `commit`.
    fn files(&self, commit: &str, text: &str) -> PathBuf {
        let dir = self.root.join("out");
        std::fs::create_dir_all(&dir).unwrap();
        FILES.iter().for_each(|name| std::fs::write(dir.join(name), text).unwrap());
        std::fs::write(dir.join("inventory.json"), json!({"commit": commit, "text": text}).to_string()).unwrap();
        dir
    }

    fn origin(&self, args: &[&str]) -> String {
        git(&self.root.join("origin.git"), args)
    }
}

impl Drop for Sandbox {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.root);
    }
}

fn git(dir: &Path, args: &[&str]) -> String {
    let output = Command::new("git")
        .args(args)
        .current_dir(dir)
        .envs(["GIT_AUTHOR_NAME", "GIT_COMMITTER_NAME"].map(|k| (k, "dev")))
        .envs(["GIT_AUTHOR_EMAIL", "GIT_COMMITTER_EMAIL"].map(|k| (k, "dev@example.test")))
        .output()
        .unwrap();
    assert!(output.status.success(), "git {args:?}: {}", String::from_utf8_lossy(&output.stderr));
    String::from_utf8_lossy(&output.stdout).trim().to_string()
}

#[test]
fn publishing_only_ever_adds_to_its_own_branch() {
    let sandbox = Sandbox::new("publish");
    let first = git(&sandbox.git.dir, &["rev-parse", "HEAD"]);
    assert_eq!(sandbox.git.published_inventory(), Ok(None));

    let files = sandbox.files(&first, "v1\r\n");
    assert_eq!(publish(&sandbox.git, &files, &first).unwrap(), format!("published {first} to coverage"));
    let head = sandbox.origin(&["rev-parse", "coverage"]);
    let names: Vec<_> = sandbox.origin(&["ls-tree", "--name-only", "coverage"]).lines().map(String::from).collect();
    let mut expected = FILES.map(String::from);
    expected.sort();
    assert_eq!(names, expected);
    assert_eq!(sandbox.origin(&["log", "-1", "--format=%an", "coverage"]), "github-actions[bot]");
    assert_eq!(sandbox.git.published_inventory().unwrap().unwrap()["commit"], first.as_str());

    // The same files again: no commit.
    assert_eq!(publish(&sandbox.git, &files, &first).unwrap(), "coverage is already up to date");
    assert_eq!(sandbox.origin(&["rev-parse", "coverage"]), head);

    // New files go on top of the old ones.
    let second = sandbox.commit("two");
    publish(&sandbox.git, &sandbox.files(&second, "v2"), &second).unwrap();
    assert_eq!(sandbox.origin(&["rev-parse", "coverage^"]), head);
    assert_eq!(sandbox.origin(&["rev-list", "--count", "coverage"]), "2");

    // An older run that finishes late does not put old results back.
    let late = publish(&sandbox.git, &sandbox.files(&first, "v1"), &first).unwrap();
    assert!(late.starts_with("skipped") && late.contains(&second), "{late}");

    // The source branch and the working folder are untouched.
    assert_eq!(sandbox.origin(&["rev-parse", "dev"]), first);
    assert_eq!(git(&sandbox.git.dir, &["status", "--porcelain"]), "");
    assert_eq!(git(&sandbox.git.dir, &["branch", "--show-current"]), "dev");
}

#[test]
fn an_incomplete_set_of_files_is_not_published() {
    let sandbox = Sandbox::new("incomplete");
    let commit = git(&sandbox.git.dir, &["rev-parse", "HEAD"]);
    let files = sandbox.files(&commit, "v1");
    std::fs::remove_file(files.join("summary.svg")).unwrap();
    assert!(publish(&sandbox.git, &files, &commit).unwrap_err().contains("summary.svg"));
    assert_eq!(sandbox.origin(&["for-each-ref", "refs/heads/coverage"]), "");
}
