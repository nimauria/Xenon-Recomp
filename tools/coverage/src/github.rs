//! Reading CI results from GitHub Actions. Nothing is built or run here.

use crate::evidence::{self, Outcome};
use crate::repo::re;
use crate::Result;
use serde_json::{json, Map, Value};
use std::collections::BTreeMap;
use std::io::{Cursor, Read, Write};
use std::process::{Command, Stdio};

/// The parts of GitHub's REST API this tool uses.
pub trait Api {
    /// `path` starts after the host, for example `/repos/owner/name/actions`.
    fn json(&self, path: &str) -> Result<Value>;
    fn bytes(&self, path: &str) -> Result<Vec<u8>>;
}

/// Uses the system's curl, which every GitHub runner and Windows 10 has.
pub struct Curl {
    pub token: String,
}

impl Api for Curl {
    fn json(&self, path: &str) -> Result<Value> {
        serde_json::from_slice(&self.bytes(path)?).map_err(|e| format!("GitHub sent an unreadable answer for {path}: {e}"))
    }

    fn bytes(&self, path: &str) -> Result<Vec<u8>> {
        // The token goes through standard input so that it never shows up in a
        // process list. curl drops it when a download moves to another host.
        let config = format!(
            "url = \"https://api.github.com{path}\"\nheader = \"Authorization: Bearer {}\"\n\
             header = \"Accept: application/vnd.github+json\"\nheader = \"X-GitHub-Api-Version: 2022-11-28\"\n",
            self.token
        );
        let mut child = Command::new("curl")
            .args(["--silent", "--show-error", "--fail", "--location", "--proto", "=https", "--retry", "3"])
            .args(["--max-time", "180", "--user-agent", "xenon-coverage", "--config", "-"])
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .map_err(|e| format!("cannot run curl: {e}"))?;
        child.stdin.take().expect("piped").write_all(config.as_bytes()).map_err(|e| format!("cannot talk to curl: {e}"))?;
        let output = child.wait_with_output().map_err(|e| format!("curl failed: {e}"))?;
        match output.status.success() {
            true => Ok(output.stdout),
            false => Err(format!("GitHub request {path} failed: {}", String::from_utf8_lossy(&output.stderr).trim())),
        }
    }
}

/// A repository, checked because it becomes part of request paths.
pub fn check_repository(name: &str) -> Result<&str> {
    re(r"^[\w.-]+/[\w.-]+$").is_match(name).then_some(name).ok_or(format!("\"{name}\" is not an owner/name repository"))
}

/// Branch names can hold characters that mean something in a URL.
fn query(text: &str) -> String {
    text.bytes()
        .map(|b| match b {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'_' | b'.' | b'~' => (b as char).to_string(),
            _ => format!("%{b:02X}"),
        })
        .collect()
}

/// (platform, workflow file); the job has the platform's name.
const WORKFLOWS: [(&str, &str); 2] = [("linux", "linux.yml"), ("windows", "windows.yml")];

/// A clock that tests can replace.
pub trait Clock {
    fn seconds(&mut self) -> u64;
    fn sleep(&mut self, seconds: u64);
}

pub struct RealClock(pub std::time::Instant);

impl Clock for RealClock {
    fn seconds(&mut self) -> u64 {
        self.0.elapsed().as_secs()
    }
    fn sleep(&mut self, seconds: u64) {
        std::thread::sleep(std::time::Duration::from_secs(seconds));
    }
}

/// Runs of one workflow, newest first. GitHub's own filters are checked again,
/// because an ignored filter would mix in another commit's results.
fn runs(api: &dyn Api, repo: &str, workflow: &str, branch: &str, sha: Option<&str>, event: &str) -> Result<Vec<Value>> {
    let mut path = format!(
        "/repos/{repo}/actions/workflows/{workflow}/runs?per_page=30&event={}&branch={}",
        query(event),
        query(branch)
    );
    if let Some(sha) = sha {
        path += &format!("&head_sha={}", query(sha));
    }
    let answer = api.json(&path)?;
    let mut runs: Vec<_> = answer["workflow_runs"].as_array().cloned().unwrap_or_default();
    runs.retain(|run| {
        run["head_branch"] == branch && run["event"] == event && sha.is_none_or(|sha| run["head_sha"] == sha)
    });
    runs.sort_by_key(|run| std::cmp::Reverse(run["id"].as_u64()));
    Ok(runs)
}

fn read_results(api: &dyn Api, repo: &str, run: &Value, platform: &str) -> Result<BTreeMap<String, Outcome>> {
    let id = run["id"].as_u64().ok_or("the run has no number")?;
    let artifacts = api.json(&format!("/repos/{repo}/actions/runs/{id}/artifacts?per_page=100"))?;
    let wanted = format!("ctest-results-{platform}");
    let artifact = artifacts["artifacts"].as_array().into_iter().flatten().find(|a| a["name"] == wanted && a["expired"] != true);
    if let Some(number) = artifact.and_then(|a| a["id"].as_u64()) {
        let from_artifact = api
            .bytes(&format!("/repos/{repo}/actions/artifacts/{number}/zip"))
            .and_then(|bytes| first_xml(&bytes))
            .and_then(|text| evidence::parse_junit(&text));
        match from_artifact {
            Ok(results) => return Ok(results),
            Err(problem) => eprintln!("{platform}: {problem}; reading the job log instead"),
        }
    }
    let jobs = api.json(&format!("/repos/{repo}/actions/runs/{id}/jobs?per_page=100"))?;
    let job = jobs["jobs"].as_array().into_iter().flatten().find(|job| job["name"] == platform);
    let job = job.and_then(|job| job["id"].as_u64()).ok_or(format!("the run has no job named {platform}"))?;
    let log = api.bytes(&format!("/repos/{repo}/actions/jobs/{job}/logs"))?;
    let results = evidence::parse_ctest_log(&String::from_utf8_lossy(&log));
    if results.is_empty() { Err("the job log has no CTest results".into()) } else { Ok(results) }
}

fn first_xml(archive: &[u8]) -> Result<String> {
    let broken = |e: &dyn std::fmt::Display| format!("the stored test results are unreadable ({e})");
    let mut archive = zip::ZipArchive::new(Cursor::new(archive)).map_err(|e| broken(&e))?;
    for index in 0..archive.len() {
        let file = archive.by_index(index).map_err(|e| broken(&e))?;
        if file.name().is_ok_and(|name| name.ends_with(".xml")) {
            let mut text = String::new();
            // Far above any real report, so a bad archive cannot fill memory.
            file.take(64 << 20).read_to_string(&mut text).map_err(|e| broken(&e))?;
            return Ok(text);
        }
    }
    Err(broken(&"no XML file"))
}

/// Reads both platforms' results for `sha`, waiting up to `wait` seconds for
/// runs that are still going. A platform with no finished run for that commit
/// uses the branch's newest finished run and says which commit it is from.
pub fn collect(api: &dyn Api, repo: &str, branch: &str, sha: &str, wait: u64, clock: &mut dyn Clock) -> Value {
    let done = |run: &Value| run["status"] == "completed";
    let deadline = clock.seconds() + wait;
    loop {
        let waiting = WORKFLOWS.iter().any(|(_, workflow)| {
            runs(api, repo, workflow, branch, Some(sha), "push").is_ok_and(|runs| !runs.is_empty() && !runs.iter().any(done))
        });
        let now = clock.seconds();
        if !waiting || now >= deadline {
            break;
        }
        println!("waiting for the platform test runs of {sha}");
        clock.sleep((deadline - now).min(60));
    }
    let mut platforms = Map::new();
    for (platform, workflow) in WORKFLOWS {
        let result = (|| {
            let find = |sha| runs(api, repo, workflow, branch, sha, "push").map(|runs| runs.into_iter().find(done));
            let run = match find(Some(sha))? {
                Some(run) => run,
                None => find(None)?.ok_or("no finished run on this branch")?,
            };
            let tests: Map<_, _> =
                read_results(api, repo, &run, platform)?.into_iter().map(|(name, o)| (name, json!(o.id()))).collect();
            println!("{platform}: {} tests from {}", tests.len(), run["head_sha"].as_str().unwrap_or("?"));
            Ok::<_, String>(json!({"commit": run["head_sha"], "url": run["html_url"], "tests": tests}))
        })();
        let report = result.unwrap_or_else(|problem| {
            println!("{platform}: unavailable: {problem}");
            json!({"unavailable": problem})
        });
        platforms.insert(platform.into(), report);
    }
    json!({"schema": 1, "platforms": platforms})
}

#[derive(Debug, PartialEq)]
pub enum Gate {
    Passed,
    Pending(String),
    Failed(String),
}

/// Whether one platform's workflow passed for exactly this commit and event.
pub fn platform_gate(api: &dyn Api, repo: &str, platform: &str, sha: &str, event: &str, branch: &str) -> Result<Gate> {
    let workflow = format!("{platform}.yml");
    let found = runs(api, repo, &workflow, branch, Some(sha), event)?;
    let Some(run) = found.first() else { return Ok(Gate::Pending("no run for this commit yet".into())) };
    if run["status"] != "completed" {
        return Ok(Gate::Pending(run["status"].as_str().unwrap_or("unknown").into()));
    }
    if run["conclusion"] != "success" {
        return Ok(Gate::Failed(format!("the workflow ended with {}: {}", run["conclusion"], run["html_url"])));
    }
    let jobs = api.json(&format!("/repos/{repo}/actions/runs/{}/jobs?per_page=100", run["id"]))?;
    let jobs: Vec<_> = jobs["jobs"].as_array().into_iter().flatten().filter(|job| job["name"] == platform).collect();
    match jobs[..] {
        [job] if job["conclusion"] == "success" => Ok(Gate::Passed),
        _ => Ok(Gate::Failed(format!("the {platform} job was missing, skipped or unsuccessful"))),
    }
}

/// Waits until both platforms passed. The error says what went wrong.
pub fn require_platforms(
    api: &dyn Api, repo: &str, sha: &str, event: &str, branch: &str, wait: u64, clock: &mut dyn Clock,
) -> Result<()> {
    if !matches!(event, "push" | "pull_request" | "workflow_dispatch") {
        return Err(format!("unsupported event {event}"));
    }
    let deadline = clock.seconds() + wait;
    loop {
        let mut pending = Vec::new();
        for (platform, _) in WORKFLOWS {
            let gate = platform_gate(api, repo, platform, sha, event, branch)?;
            println!("{platform}: {gate:?}");
            match gate {
                Gate::Passed => {}
                Gate::Pending(why) => pending.push(format!("{platform}: {why}")),
                Gate::Failed(why) => return Err(format!("{platform}: {why}")),
            }
        }
        let now = clock.seconds();
        if pending.is_empty() {
            return Ok(());
        }
        if now >= deadline {
            return Err(format!("the platform workflows did not finish in time: {}", pending.join(", ")));
        }
        clock.sleep((deadline - now).min(30));
    }
}
