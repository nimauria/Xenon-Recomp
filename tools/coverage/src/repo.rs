//! Read access to the repository's source files.

use crate::Result;
use regex::Regex;
use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, OnceLock};

/// The source tree being measured. `overlay` replaces file contents by path,
/// which lets tests ask "what if this file said something else".
#[derive(Clone, Debug)]
pub struct Repo {
    pub root: PathBuf,
    pub overlay: BTreeMap<String, String>,
}

impl Repo {
    pub fn new(root: impl Into<PathBuf>) -> Self {
        Self { root: root.into(), overlay: BTreeMap::new() }
    }

    /// The repository this program was built from, or the one the current
    /// directory is in.
    pub fn locate() -> Result<Self> {
        let here = std::env::current_dir().map_err(|e| format!("cannot read the current directory: {e}"))?;
        let built_from = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
        here.ancestors()
            .chain(built_from.ancestors())
            .find(|dir| dir.join("tools/coverage/coverage.json").is_file())
            .map(Self::new)
            .ok_or_else(|| "run this from inside a Xenon-Recomp checkout".into())
    }

    /// File contents with `\n` line ends. Paths use `/` and may not leave the
    /// repository.
    pub fn read(&self, path: &str) -> Result<String> {
        if let Some(text) = self.overlay.get(path) {
            return Ok(text.clone());
        }
        if path.starts_with('/') || path.contains('\\') || path.contains(':') || path.split('/').any(|p| p == "..") {
            return Err(format!("source path escapes repository: {path}"));
        }
        let text = fs::read_to_string(self.root.join(path)).map_err(|e| format!("cannot read {path}: {e}"))?;
        Ok(text.replace("\r\n", "\n"))
    }

    /// Every file under `dir` whose name ends with one of `suffixes`, sorted.
    pub fn files(&self, dir: &str, suffixes: &[&str]) -> Vec<String> {
        fn walk(dir: &Path, prefix: &str, out: &mut Vec<String>) {
            for entry in fs::read_dir(dir).into_iter().flatten().flatten() {
                let name = format!("{prefix}/{}", entry.file_name().to_string_lossy());
                match entry.file_type() {
                    Ok(kind) if kind.is_dir() => walk(&entry.path(), &name, out),
                    Ok(kind) if kind.is_file() => out.push(name),
                    _ => {}
                }
            }
        }
        let mut found = Vec::new();
        walk(&self.root.join(dir), dir, &mut found);
        let prefix = format!("{dir}/");
        found.extend(self.overlay.keys().filter(|p| p.starts_with(&prefix)).cloned());
        found.retain(|path| suffixes.iter().any(|suffix| path.ends_with(suffix)));
        found.sort();
        found.dedup();
        found
    }
}

/// Compiled patterns, kept for the life of the program.
pub fn re(pattern: &str) -> &'static Regex {
    static CACHE: OnceLock<Mutex<BTreeMap<String, &'static Regex>>> = OnceLock::new();
    let mut cache = CACHE.get_or_init(Default::default).lock().unwrap_or_else(|e| e.into_inner());
    if let Some(found) = cache.get(pattern) {
        return found;
    }
    let compiled: &'static Regex = Box::leak(Box::new(Regex::new(pattern).expect("valid built-in pattern")));
    cache.insert(pattern.to_string(), compiled);
    compiled
}
