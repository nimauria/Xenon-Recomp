//! Puts the generated files on their own branch.
//!
//! That branch holds nothing but the current results, so publishing never
//! changes a source branch, needs no pull request, and is never merged.

use crate::report::{FILES, INVENTORY};
use crate::Result;
use serde_json::Value;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

pub const BRANCH: &str = "coverage";
const REF: &str = "refs/heads/coverage";
const NAME: &str = "github-actions[bot]";
const EMAIL: &str = "41898282+github-actions[bot]@users.noreply.github.com";

pub struct Git {
    pub dir: PathBuf,
}

impl Git {
    fn run(&self, args: &[&str], input: &[u8]) -> Result<Vec<u8>> {
        let mut child = Command::new("git")
            .args(args)
            .current_dir(&self.dir)
            .env("GIT_AUTHOR_NAME", NAME)
            .env("GIT_AUTHOR_EMAIL", EMAIL)
            .env("GIT_COMMITTER_NAME", NAME)
            .env("GIT_COMMITTER_EMAIL", EMAIL)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .map_err(|e| format!("cannot run git: {e}"))?;
        // Git may finish without reading its input; its status is what counts.
        let _ = child.stdin.take().expect("piped").write_all(input);
        let output = child.wait_with_output().map_err(|e| format!("git failed: {e}"))?;
        match output.status.success() {
            true => Ok(output.stdout),
            false => Err(format!("git {} failed: {}", args[0], String::from_utf8_lossy(&output.stderr).trim())),
        }
    }

    pub fn text(&self, args: &[&str]) -> Result<String> {
        Ok(String::from_utf8_lossy(&self.run(args, b"")?).trim().to_string())
    }

    /// The commit the published branch is at, fetched from `origin`.
    fn published(&self) -> Result<Option<String>> {
        if self.text(&["ls-remote", "origin", REF])?.is_empty() {
            return Ok(None);
        }
        self.text(&["fetch", "--quiet", "--no-tags", "origin", REF])?;
        self.text(&["rev-parse", "FETCH_HEAD"]).map(Some)
    }

    /// The last published `inventory.json`, if there is one.
    pub fn published_inventory(&self) -> Result<Option<Value>> {
        let Some(head) = self.published()? else { return Ok(None) };
        let bytes = self.run(&["show", &format!("{head}:{INVENTORY}")], b"")?;
        serde_json::from_slice(&bytes).map(Some).map_err(|e| format!("the published {INVENTORY} is unreadable: {e}"))
    }
}

/// Commits the files in `from` on top of the published branch. Returns a line
/// saying what happened.
pub fn publish(git: &Git, from: &Path, commit: &str) -> Result<String> {
    let mut listing = String::new();
    for name in FILES {
        let bytes = std::fs::read(from.join(name)).map_err(|e| format!("cannot read {name} to publish it: {e}"))?;
        let blob = git.run(&["hash-object", "-w", "--no-filters", "--stdin"], &bytes)?;
        listing += &format!("100644 blob {}\t{name}\n", String::from_utf8_lossy(&blob).trim());
    }
    let tree = String::from_utf8_lossy(&git.run(&["mktree"], listing.as_bytes())?).trim().to_string();
    let mut last = String::new();
    // Another run may publish between reading the branch and pushing to it.
    for _ in 0..3 {
        let parent = git.published()?;
        if let Some(parent) = &parent {
            if git.text(&["rev-parse", &format!("{parent}^{{tree}}")])? == tree {
                return Ok(format!("{BRANCH} is already up to date"));
            }
            let shown = git.run(&["show", &format!("{parent}:{INVENTORY}")], b"").unwrap_or_default();
            let shown: Value = serde_json::from_slice(&shown).unwrap_or_default();
            let shown = shown["commit"].as_str().unwrap_or_default();
            let newer = shown != commit && git.text(&["merge-base", "--is-ancestor", commit, shown]).is_ok();
            if !shown.is_empty() && newer {
                return Ok(format!("skipped: {BRANCH} already shows the newer revision {shown}"));
            }
        }
        let message = format!("Coverage at {commit}");
        let mut args = vec!["commit-tree", &tree, "-m", &message];
        if let Some(parent) = &parent {
            args.extend(["-p", parent]);
        }
        let new = git.text(&args)?;
        // Without a leading "+" git refuses to drop anything already there.
        match git.text(&["push", "--quiet", "origin", &format!("{new}:{REF}")]) {
            Ok(_) => return Ok(format!("published {commit} to {BRANCH}")),
            Err(problem) => last = problem,
        }
    }
    Err(last)
}
