use serde_json::Value;
use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use xenon_coverage::changes::Changes;
use xenon_coverage::inventory::Area;
use xenon_coverage::model::{Counts, Model, Scan};
use xenon_coverage::publish::Git;
use xenon_coverage::repo::Repo;
use xenon_coverage::{dashboard, evidence, github, publish, report, signals, Result};

const HELP: &str = "Measures how much of the Xbox 360 Xenon implements.

usage: xenon-coverage <command> [options]

  generate          write the report, picture, dashboard and data
    --out DIR         where to write them (default: build/coverage)
    --ci FILE         CI results from `collect`
    --published       compare with, and reuse CI results from, the published
                      coverage branch of `origin`
    --commit SHA      revision being measured (default: HEAD)
  check             check the source scan and the reviewed entries
    --registry FILE   also compare with the output of `import-scanner --registry`
  collect           read the Windows and Linux test results from GitHub Actions
    --out FILE --branch NAME --sha SHA [--wait-minutes N] [--repository OWNER/NAME]
  publish           put generated files on the coverage branch of `origin`
    --from DIR --commit SHA
  check-ctest FILE  fail unless every test in a CTest report ran and passed
  check-platforms   fail unless the Windows and Linux workflows passed
    --wait-seconds N  (reads GITHUB_REPOSITORY and XENON_CI_SHA, _EVENT, _BRANCH)

collect and check-platforms need GITHUB_TOKEN or GH_TOKEN.";

struct Args {
    options: BTreeMap<String, String>,
    plain: Vec<String>,
}

impl Args {
    fn parse(args: &[String], with_value: &[&str], flags: &[&str], plain: usize) -> Result<Self> {
        let mut parsed = Args { options: BTreeMap::new(), plain: Vec::new() };
        let mut rest = args.iter();
        while let Some(arg) = rest.next() {
            match arg.strip_prefix("--") {
                Some(name) if with_value.contains(&name) => {
                    let value = rest.next().ok_or(format!("--{name} needs a value"))?;
                    parsed.options.insert(name.into(), value.clone());
                }
                Some(name) if flags.contains(&name) => drop(parsed.options.insert(name.into(), String::new())),
                Some(name) => return Err(format!("unknown option --{name}")),
                None => parsed.plain.push(arg.clone()),
            }
        }
        match parsed.plain.len() == plain {
            true => Ok(parsed),
            false => Err("wrong number of arguments; run with --help".into()),
        }
    }

    fn get(&self, name: &str) -> Option<&str> {
        self.options.get(name).map(String::as_str)
    }

    fn need(&self, name: &str) -> Result<&str> {
        self.get(name).filter(|value| !value.is_empty()).ok_or(format!("--{name} is required"))
    }

    fn number(&self, name: &str) -> Result<u64> {
        self.get(name).map_or(Ok(0), |n| n.parse().map_err(|_| format!("--{name} needs a whole number")))
    }
}

fn env(name: &str) -> Result<String> {
    std::env::var(name).ok().filter(|value| !value.is_empty()).ok_or(format!("{name} is not set"))
}

fn token() -> Result<String> {
    env("GITHUB_TOKEN").or_else(|_| env("GH_TOKEN"))
}

fn read(path: &str) -> Result<String> {
    // PowerShell 5 writes redirected output as UTF-16.
    let bytes = fs::read(path).map_err(|e| format!("cannot read {path}: {e}"))?;
    if let Some(rest) = bytes.strip_prefix(&[0xFF, 0xFE]) {
        let units: Vec<_> = rest.as_chunks().0.iter().map(|pair| u16::from_le_bytes(*pair)).collect();
        return Ok(String::from_utf16_lossy(&units));
    }
    Ok(String::from_utf8_lossy(bytes.strip_prefix(&[0xEF, 0xBB, 0xBF]).unwrap_or(&bytes)).into_owned())
}

fn write(path: &Path, text: &str) -> Result<()> {
    path.parent().map_or(Ok(()), fs::create_dir_all).map_err(|e| format!("cannot create the output folder: {e}"))?;
    fs::write(path, text).map_err(|e| format!("cannot write {}: {e}", path.display()))
}

fn print_counts(model: &Model) {
    for area in Area::ALL {
        let c = Counts::of(model.area(area));
        println!("{}: {} of {} working ({})", area.title(), c.working(), c.total(), c.percent(c.working()));
    }
}

fn generate(args: &Args) -> Result<()> {
    let repo = Repo::locate()?;
    let git = Git { dir: repo.root.clone() };
    let commit = match args.get("commit") {
        Some(commit) => commit.to_string(),
        None => git.text(&["rev-parse", "HEAD"]).unwrap_or_default(),
    };
    let ci = args.get("ci").map(|path| {
        serde_json::from_str::<Value>(&read(path)?).map_err(|e| format!("cannot read CI results from {path}: {e}"))
    });
    let ci = ci.transpose()?;
    let prior = if args.get("published").is_some() { git.published_inventory()? } else { None };
    let model = Scan::new(&repo)?.apply(&commit, ci.as_ref(), prior.as_ref());

    let out = args.get("out").map_or_else(|| repo.root.join("build/coverage"), PathBuf::from);
    let inventory = model.json();
    write(&out.join(report::REPORT), &report::report_md(&model))?;
    write(&out.join(report::SUMMARY), &report::summary_svg(&model))?;
    write(&out.join(report::DASHBOARD), &dashboard::html(&model))?;
    write(&out.join(report::INVENTORY), &inventory)?;
    print_counts(&model);
    println!("written to {}", out.display());

    if let Some(prior) = &prior {
        let now = serde_json::from_str(&inventory).map_err(|e| format!("internal error: {e}"))?;
        let text = Changes::between(prior, &now).markdown();
        match std::env::var("GITHUB_STEP_SUMMARY") {
            Ok(path) if !path.is_empty() => {
                let before = fs::read_to_string(&path).unwrap_or_default();
                write(Path::new(&path), &format!("{before}## Coverage changes\n\n{text}"))?;
            }
            _ => println!("\n{text}"),
        }
    }
    fail_on_errors(&model)
}

fn fail_on_errors(model: &Model) -> Result<()> {
    let errors: Vec<_> = model.errors().map(|problem| format!("  {problem}")).collect();
    match errors.is_empty() {
        true => Ok(()),
        false => Err(format!("{} problem(s) to fix:\n{}", errors.len(), errors.join("\n"))),
    }
}

/// Compares the source scan with what the built program really registers.
fn check_registry(repo: &Repo, listing: &str) -> Result<()> {
    let differences = signals::compare_with_registry(repo, listing)?;
    match differences.is_empty() {
        true => Ok(()),
        false => Err(format!("the source scan disagrees with the built program:\n  {}", differences.join("\n  "))),
    }
}

fn run(args: &[String]) -> Result<()> {
    let (command, rest) = args.split_first().map_or(("--help", args), |(c, rest)| (c.as_str(), rest));
    match command {
        "generate" => generate(&Args::parse(rest, &["out", "ci", "commit"], &["published"], 0)?),
        "check" => {
            let args = Args::parse(rest, &["registry"], &[], 0)?;
            let repo = Repo::locate()?;
            let model = Scan::new(&repo)?.apply("", None, None);
            print_counts(&model);
            for problem in model.problems.iter().filter(|p| p.kind != "ci_missing") {
                println!("{}: {problem}", problem.severity);
            }
            if let Some(path) = args.get("registry") {
                check_registry(&repo, &read(path)?)?;
            }
            fail_on_errors(&model)
        }
        "collect" => {
            let args = Args::parse(rest, &["out", "branch", "sha", "wait-minutes", "repository"], &[], 0)?;
            let repository = args.get("repository").map(String::from).map_or_else(|| env("GITHUB_REPOSITORY"), Ok)?;
            let api = github::Curl { token: token()? };
            let mut clock = github::RealClock(std::time::Instant::now());
            let wait = args.number("wait-minutes")? * 60;
            let repository = github::check_repository(&repository)?;
            let found = github::collect(&api, repository, args.need("branch")?, args.need("sha")?, wait, &mut clock);
            write(Path::new(args.need("out")?), &format!("{found:#}\n"))
        }
        "publish" => {
            let args = Args::parse(rest, &["from", "commit"], &[], 0)?;
            let git = Git { dir: Repo::locate()?.root };
            println!("{}", publish::publish(&git, Path::new(args.need("from")?), args.need("commit")?)?);
            Ok(())
        }
        "check-ctest" => {
            let args = Args::parse(rest, &[], &[], 1)?;
            let (total, failed, skipped) = evidence::count_junit(&read(&args.plain[0])?)?;
            println!("CTest: {total} tests, {failed} failed, {skipped} skipped");
            if failed + skipped > 0 { Err("every test has to run and pass".into()) } else { Ok(()) }
        }
        "check-platforms" => {
            let args = Args::parse(rest, &["wait-seconds"], &[], 0)?;
            let (repository, sha) = (env("GITHUB_REPOSITORY")?, env("XENON_CI_SHA")?);
            let (event, branch) = (env("XENON_CI_EVENT")?, env("XENON_CI_BRANCH")?);
            let api = github::Curl { token: token()? };
            let mut clock = github::RealClock(std::time::Instant::now());
            let repository = github::check_repository(&repository)?;
            github::require_platforms(&api, repository, &sha, &event, &branch, args.number("wait-seconds")?, &mut clock)
        }
        "--help" | "-h" | "help" => {
            println!("{HELP}");
            Ok(())
        }
        other => Err(format!("unknown command {other}; run with --help")),
    }
}

fn main() -> ExitCode {
    let args: Vec<_> = std::env::args().skip(1).collect();
    match run(&args) {
        Ok(()) => ExitCode::SUCCESS,
        Err(problem) => {
            eprintln!("error: {problem}");
            ExitCode::FAILURE
        }
    }
}
