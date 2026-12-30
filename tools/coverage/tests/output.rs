//! What is written, what is reported as changed, and what CI is set up to do.

mod common;
use common::*;
use serde_json::{json, Value};
use xenon_coverage::changes::Changes;
use xenon_coverage::inventory::Area;
use xenon_coverage::model::{Counts, Scan, State};
use xenon_coverage::{dashboard, report};

#[test]
fn the_same_input_gives_the_same_files() {
    let (a, b) = (model(), model());
    assert_eq!(report::report_md(&a), report::report_md(&b));
    assert_eq!(report::summary_svg(&a), report::summary_svg(&b));
    assert_eq!(dashboard::html(&a), dashboard::html(&b));
    assert_eq!(a.json(), b.json());
}

#[test]
fn every_file_shows_the_same_numbers() {
    let model = model();
    let (data, svg, text) = (data(&model), report::summary_svg(&model), report::report_md(&model));
    assert_eq!(data["operations"].as_array().unwrap().len(), model.rows.len());
    for area in Area::ALL {
        let counts = Counts::of(model.area(area));
        let of = format!("{} of {} working ({})", counts.working(), counts.total(), counts.percent(counts.working()));
        assert!(svg.contains(&of), "{of}");
        assert_eq!(data["areas"][area.id()]["working"], counts.working());
        let rows = data["operations"].as_array().unwrap().iter().filter(|r| r["area"] == area.id());
        assert_eq!(rows.filter(|r| r["state"] == "missing").count(), counts.get(State::Missing));
        assert!(text.contains(&format!("| {} | {} | {} (", area.title(), counts.total(), counts.working())));
    }
}

#[test]
fn the_picture_is_valid_and_stays_inside_its_frame() {
    let svg = report::summary_svg(&model());
    let xml = roxmltree::Document::parse(&svg).unwrap();
    let number = |node: roxmltree::Node, name: &str| node.attribute(name).unwrap().parse::<f64>().unwrap();
    let height = number(xml.root_element(), "height");
    for rect in xml.descendants().filter(|n| n.has_tag_name("rect")) {
        let x = rect.attribute("x").map_or(0.0, |_| number(rect, "x"));
        let y = rect.attribute("y").map_or(0.0, |_| number(rect, "y"));
        assert!(number(rect, "width") > 0.0 && number(rect, "height") > 0.0);
        assert!(x + number(rect, "width") <= 1200.0 && y + number(rect, "height") <= height);
    }
    for text in xml.descendants().filter(|n| n.has_tag_name("text")) {
        let width = text.text().unwrap().chars().count() as f64 * number(text, "font-size") * 0.6;
        assert!(width < 1130.0 && number(text, "y") < height, "{:?}", text.text());
    }
}

#[test]
fn the_dashboard_holds_the_data_and_cannot_be_broken_by_it() {
    let mut model = model();
    model.rows[0].signal.detail = "</script><script>alert(1)</script>".into();
    let html = dashboard::html(&model);
    assert_eq!(html.matches("</script>").count(), 1);
    let start = html.find("const data = ").unwrap() + 13;
    let line = html[start..].lines().next().unwrap().trim_end_matches(';');
    let data: Value = serde_json::from_str(line).unwrap();
    assert_eq!(data["rows"].as_array().unwrap().len(), model.rows.len());
    assert_eq!(data["rows"][0][5], "</script><script>alert(1)</script>");
    assert!(html.contains("id=\"search\"") && !html.contains("innerHTML"));
}

fn before() -> Value {
    data(&model())
}

#[test]
fn nothing_new_is_no_change() {
    let mut later = before();
    later["commit"] = json!(OTHER);
    let changes = Changes::between(&before(), &later);
    assert!(changes.is_empty(), "{changes:?}");
    assert!(changes.markdown().starts_with("Nothing changed"));
}

#[test]
fn added_removed_and_renamed_operations_are_told_apart() {
    let catalog = "src/cpu/ppc/decoder/opcode_catalog.inc";
    let mut changed = repo_with(catalog, |t| {
        t.replace("X(0x38000000u, \"addi\", D, Integer, General)\n", "")
            + "X(0x12345678u, \"audit_new_opcode\", D, Integer, General)\n"
    });
    let types = "include/xenon/gpu/types.hpp";
    let renamed = changed.read(types).unwrap().replace("MemWriteCounter =", "MemWriteCount =");
    changed.overlay.insert(types.into(), renamed);
    let scan = Scan::new(&changed).unwrap();
    let model = scan.apply(COMMIT, Some(&passing()), None);
    assert!(model.errors().any(|p| p.kind == "unknown_operation" && p.id.as_deref() == Some("ppc:addi")));
    let changes = Changes::between(&before(), &data(&model));
    assert_eq!(changes.added, ["ppc:audit_new_opcode"]);
    assert_eq!(changes.removed, ["ppc:addi"]);
    assert_eq!(changes.renamed, [("pm4:type3:MemWriteCounter".into(), "pm4:type3:MemWriteCount".into())]);
    assert!(changes.new_problems.iter().any(|p| p.starts_with("ppc:addi")));
}

#[test]
fn regressions_and_progress_are_told_apart() {
    let bad = ci(COMMIT, |tests, _| drop(tests.insert("xenon_tls_export_tests".into(), json!("timeout"))));
    let worse = data(&scan().apply(COMMIT, Some(&bad), None));
    let changes = Changes::between(&before(), &worse);
    let lost: Vec<_> = changes.worse.iter().filter(|c| c.1 == "verified").map(|c| c.0.as_str()).collect();
    let tls = ["Alloc", "Free", "GetValue", "SetValue"].map(|n| format!("kernel:registered:KeTls{n}"));
    assert_eq!(lost, tls);
    assert!(changes.better.is_empty() && changes.markdown().starts_with("### Got worse"));
    assert_eq!(Changes::between(&worse, &before()).better.len(), changes.worse.len());
}

#[test]
fn a_newly_registered_export_is_progress_and_a_moved_one_is_noted() {
    let (mut old, new) = (before(), before());
    let rows = old["operations"].as_array_mut().unwrap();
    let find = |rows: &mut Vec<Value>, id: &str| rows.iter().position(|r| r["id"] == id).unwrap();
    let at = find(rows, "kernel:registered:KeSetEvent");
    rows[at]["id"] = json!("kernel:missing:KeSetEvent");
    rows[at]["state"] = json!("missing");
    let at = find(rows, "ppc:addi");
    rows[at]["found"] = json!("handled in src/cpu/ppc/lifter/old.cpp");
    let changes = Changes::between(&old, &new);
    assert_eq!(changes.better.iter().map(|c| c.0.as_str()).collect::<Vec<_>>(), ["kernel:registered:KeSetEvent"]);
    assert_eq!(changes.moved, ["ppc:addi"]);
    assert!(changes.renamed.is_empty() && changes.added.is_empty() && changes.removed.is_empty());
}

#[test]
fn workflows_and_readme_fit_together() {
    let read = |path: &str| repo().read(path).unwrap();
    let workflow = |name: &str| read(&format!(".github/workflows/{name}.yml"));
    let (ci, windows, linux) = (workflow("ci"), workflow("windows"), workflow("linux"));
    for part in ["name: Xenon CI", "platform-results:", "coverage-tool:", "linux-sanitizers:", "check-platforms"] {
        assert!(ci.contains(part), "ci.yml: {part}");
    }
    for part in ["ilammy/msvc-dev-cmd@v1", "where.exe cl.exe", "ctest --test-dir build/windows-x64-debug"] {
        assert!(windows.contains(part), "windows.yml: {part}");
    }
    assert!(linux.contains("ctest --test-dir build/linux-x64-debug"));
    for (name, text) in [("windows", &windows), ("linux", &linux)] {
        assert!(text.contains(&format!("name: ctest-results-{name}")) && text.contains("--timeout 900"));
        assert!(text.contains("check-ctest") && text.contains("check --registry"), "{name}");
    }

    let refresh = workflow("coverage-refresh") + &workflow("coverage-publish");
    assert!(refresh.contains("    branches:\n      - development-restructure\n"));
    assert!(refresh.contains("github.event_name == 'push' && github.sha || 'refs/heads/development-restructure'"));
    // Only pushes to that branch, the schedule and a person can start it, and
    // it can never rewrite a branch.
    assert!(!regex::Regex::new(r"\bpull_request(_target)?:").unwrap().is_match(&refresh));
    assert!(refresh.contains("schedule:") && refresh.contains("workflow_dispatch:"));
    assert!(!refresh.contains("--force") && !refresh.contains("pull-requests: write"));
    let publish = workflow("coverage-publish");
    let (measure, publish) = publish.split_once("\n  publish:\n").unwrap();
    assert!(measure.contains("persist-credentials: false") && !measure.contains("contents: write"));
    assert!(publish.contains("contents: write"));

    let readme = read("README.md");
    for name in ["windows.yml", "linux.yml", "ci.yml"] {
        assert!(readme.contains(&format!("actions/workflows/{name}/badge.svg?branch=development-restructure&event=push")));
    }
    assert!(readme.contains("https://raw.githubusercontent.com/nimauria/Xenon-Recomp/coverage/summary.svg"));
    assert!(readme.contains("https://github.com/nimauria/Xenon-Recomp/tree/coverage"));
}
