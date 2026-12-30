//! Reviewed entries, test evidence, and the state each operation ends up in.

mod common;
use common::*;
use serde_json::{json, Map, Value};
use xenon_coverage::evidence::{self, Outcome, Results};
use xenon_coverage::manifest::{self, Reviewed};
use xenon_coverage::model::{Counts, Problem, State};

fn entries(rows: Vec<Value>) -> (std::collections::BTreeMap<String, manifest::Entry>, Vec<Problem>) {
    let mut repo = repo();
    repo.overlay.insert(manifest::PATH.into(), json!({"schema": 1, "entries": rows}).to_string());
    manifest::load(&repo, &scan().items, &scan().targets).unwrap()
}

fn reviewed(id: &str) -> Map<String, Value> {
    scan().entries[id].fields.clone()
}

/// The addi entry with some fields replaced; `null` removes one.
fn addi(change: Value) -> Value {
    let mut row = reviewed("ppc:addi");
    for (field, value) in change.as_object().unwrap() {
        if value.is_null() { row.remove(field); } else { row.insert(field.clone(), value.clone()); }
    }
    Value::Object(row)
}

#[test]
fn the_repositorys_own_entries_are_valid() {
    let errors: Vec<_> = model().errors().map(|p| p.to_string()).collect();
    assert!(errors.is_empty(), "{errors:#?}");
    assert!(scan().entries.len() > 40);
}

#[test]
fn a_malformed_manifest_is_an_error() {
    for text in ["{", "[1, 2]", r#"{"schema": 1}"#, r#"{"schema": 2, "entries": []}"#, r#"{"schema": true, "entries": []}"#,
                 r#"{"schema": 1, "entries": [], "extra": 1}"#,
                 r#"{"schema": 1, "entries": [], "exclusions": [{"id": "ppc:addi", "kind": "reserved", "source": "src/x", "token": "x"}]}"#,
                 r#"{"schema": 1, "entries": [], "exclusions": [{"id": "x", "kind": "reserved", "source": "src/audio/exports.cpp", "token": "no such text"}]}"#] {
        let mut repo = repo();
        repo.overlay.insert(manifest::PATH.into(), text.into());
        assert!(manifest::load(&repo, &scan().items, &scan().targets).is_err(), "{text}");
    }
}

#[test]
fn a_wrong_entry_is_reported_and_not_used() {
    for (change, expected) in [
        (json!({"state": "magic"}), "invalid reviewed state"),
        (json!({"state": []}), "invalid reviewed state"),
        (json!({"state": "unassessed"}), "invalid reviewed state"),
        (json!({"kind": "stub"}), "invalid implementation kind"),
        (json!({"unexpected": true}), "unknown field unexpected"),
        (json!({"state": "stub"}), "needs a note"),
        (json!({"state": "partial", "note": "  "}), "needs a note"),
        (json!({"shared_test": "yes"}), "shared_test"),
        (json!({"implementation": null}), "names no implementation file"),
        (json!({"implementation": "tests/cpu/x.cpp"}), "names no implementation file"),
        (json!({"implementation_token": "a token absent from source"}), "is absent from"),
        (json!({"implementation": "src/cpu/removed.cpp"}), "cannot read src/cpu/removed.cpp"),
    ] {
        let (found, problems) = entries(vec![addi(change.clone())]);
        assert!(found.is_empty(), "{change}");
        assert_eq!((problems.len(), problems[0].severity), (1, "error"), "{change}");
        assert!(problems[0].detail.contains(expected), "{change}: {}", problems[0].detail);
    }
    let (found, problems) = entries(vec![addi(json!({"id": "ppc:not_an_opcode"})), json!({"state": "verified"})]);
    assert!(found.is_empty());
    assert_eq!(problems.iter().map(|p| p.kind).collect::<Vec<_>>(), ["unknown_operation", "invalid_manifest_entry"]);
    let (found, problems) = entries(vec![addi(json!({})), addi(json!({}))]);
    assert_eq!((found.len(), problems[0].kind), (1, "duplicate_identifier"));
}

#[test]
fn a_moved_implementation_is_pointed_out() {
    let (_, problems) = entries(vec![addi(json!({"implementation": "src/cpu/removed.cpp", "implementation_token": null}))]);
    assert!(problems[0].detail.contains("may have moved to src/cpu/"), "{}", problems[0].detail);
}

#[test]
fn a_wrong_test_only_costs_the_verified_state() {
    for (change, expected) in [
        (json!({"test": null}), "needs a test"),
        (json!({"test_token": null}), "needs a test"),
        (json!({"test_token": "smoke_missing_test"}), "is absent from"),
        (json!({"test": "tests/cpu/removed_test.cpp"}), "cannot read"),
        (json!({"test": "src/audio/exports.cpp"}), "is not a test source"),
        (json!({"test_target": "xenon_missing_test"}), "is not compiled into the CTest target"),
    ] {
        let (found, problems) = entries(vec![addi(change.clone())]);
        let entry = &found["ppc:addi"];
        assert_eq!((entry.state, &entry.target), (Reviewed::ImplementedUnverified, &None), "{change}");
        assert!(!entry.fields.contains_key("test"), "{change}");
        assert_eq!((problems[0].kind, problems[0].severity), ("broken_test_reference", "error"), "{change}");
        assert!(problems[0].detail.contains(expected), "{change}: {}", problems[0].detail);
    }
}

#[test]
fn a_test_must_be_called_and_not_reused() {
    let id = "kernel:registered:KeGetCurrentProcessType";
    let (get, mut set) = (reviewed(id), reviewed("kernel:registered:KeSetCurrentProcessType"));
    set.insert("test_token".into(), get["test_token"].clone());
    let (found, problems) = entries(vec![get.clone().into(), set.into()]);
    assert!(problems[0].detail.contains(&format!("reuses the test evidence of {id}")), "{}", problems[0].detail);
    assert_eq!(found["kernel:registered:KeSetCurrentProcessType"].state, Reviewed::ImplementedUnverified);

    let (path, token) = (get["test"].as_str().unwrap(), get["test_token"].as_str().unwrap());
    let mut repo = repo_with(path, |text| {
        let mut parts = text.splitn(2, &format!("{token}(")).map(String::from).collect::<Vec<_>>();
        parts[1] = parts[1].replace(&format!("{token}("), "skipped(");
        parts.join(&format!("{token}("))
    });
    repo.overlay.insert(manifest::PATH.into(), json!({"schema": 1, "entries": [get]}).to_string());
    let (_, problems) = manifest::load(&repo, &scan().items, &scan().targets).unwrap();
    assert!(problems[0].detail.contains("never calls it"), "{}", problems[0].detail);
}

#[test]
fn verified_needs_a_passing_result() {
    let good = model();
    assert_eq!(row(&good, "ppc:addi").state, State::Verified);
    let claimed = scan().entries.values().filter(|e| e.state == Reviewed::Verified).count();
    assert_eq!(good.rows.iter().filter(|r| r.state == State::Verified).count(), claimed);

    let none = scan().apply(COMMIT, None, None);
    assert!(none.rows.iter().all(|r| !matches!(r.state, State::Verified | State::Tested)));
    assert_eq!(none.problems.iter().filter(|p| p.kind == "ci_missing").count(), 1);

    for (outcome, kind) in [("failed", "ci_failed"), ("timeout", "ci_failed"), ("not_run", "ci_not_run")] {
        let bad = ci(COMMIT, |tests, platform| {
            if platform == "linux" { tests.insert("xenon_cpu_native_smoke".into(), json!(outcome)); }
        });
        let model = scan().apply(COMMIT, Some(&bad), None);
        assert_eq!(row(&model, "ppc:addi").state, State::Implemented, "{outcome}");
        assert!(model.problems.iter().any(|p| p.kind == kind && p.id.as_deref() == Some("ppc:addi")), "{outcome}");
        assert_eq!(model.errors().count(), 0);
    }
}

#[test]
fn a_passing_test_makes_an_operation_tested_but_never_verified() {
    let (with, without) = (model(), scan().apply(COMMIT, None, None));
    let mut tested = 0;
    for (now, before) in with.rows.iter().zip(&without.rows) {
        if now.state == State::Tested {
            tested += 1;
            assert_eq!(before.state, State::Implemented);
            assert!(!now.tests.is_empty() && now.review.is_none(), "{}", now.item.id);
        }
        if now.state == State::Verified {
            assert_eq!(now.review.as_ref().unwrap().state, Reviewed::Verified);
        }
        if before.state > State::Implemented {
            assert_eq!(now.state, before.state, "{}", now.item.id);
        }
    }
    assert!(tested > 200, "{tested}");
    // A person's "implemented, unverified" and "partial" are not overruled.
    assert_eq!(row(&with, "kernel:registered:RtlFreeAnsiString").state, State::Implemented);
    assert_eq!(row(&with, "kernel:time:KeDelayExecutionThread").state, State::Partial);
}

#[test]
fn a_review_the_source_contradicts_is_reported_and_kept() {
    let path = "src/xbox/exports/xboxkrnl_time_exports.cpp";
    let handler = "\"KeStallExecutionProcessor\", &ke_stall_execution_processor";
    let changed = repo_with(path, |text| text.replace(handler, &format!("{handler}, true, \"audit\"")));
    let scan = xenon_coverage::model::Scan::new(&changed).unwrap();
    let model = scan.apply(COMMIT, Some(&passing()), None);
    let id = "kernel:time:KeStallExecutionProcessor";
    let conflicts: Vec<_> = model.problems.iter().filter(|p| p.kind == "classification_conflict").collect();
    assert!(conflicts.iter().any(|p| p.id.as_deref() == Some(id) && p.severity == "warning"));
    assert_eq!(row(&model, id).state, State::Verified);
}

#[test]
fn counts_add_up() {
    let model = model();
    let all = Counts::of(&model.rows);
    assert_eq!(all.total(), model.rows.len());
    assert_eq!(State::ALL.iter().map(|s| all.get(*s)).sum::<usize>(), all.total());
    assert_eq!(all.working(), model.rows.iter().filter(|r| r.state.works()).count());
    let four = Counts::of(&model.rows[..4]);
    assert_eq!((four.percent(1).as_str(), Counts::default().percent(0).as_str()), ("25.0%", "n/a"));
}

#[test]
fn tests_are_matched_by_names_only_they_would_use() {
    let id = |name: &str| scan().items.iter().find(|i| i.name == name && !i.source.is_empty()).unwrap().id.clone();
    let named = |text: &str, name: &str| {
        let mut repo = repo();
        repo.overlay.insert("tests/audit.cpp".into(), text.into());
        repo.overlay.insert("tests/table.inc".into(), "{\"test_vperm128_wide\"}".into());
        let targets = [("audit".to_string(), ["tests/audit.cpp".to_string()].into())].into();
        evidence::discover(&repo, &scan().items, &targets).0.contains_key(&id(name))
    };
    assert!(named("call(KeQuerySystemTime);", "KeQuerySystemTime"));
    assert!(named("void test_ke_query_system_time_writes() {}", "KeQuerySystemTime"));
    assert!(!named("KeQuerySystemTimeExtra", "KeQuerySystemTime"));
    assert!(named("\"addi\"", "addi") && !named("addi", "addi"));
    assert!(named("void smoke_addi3() {}", "addi") && !named("void smoke_addis() {}", "addi"));
    assert!(named("\"test_vaddfp_1\"", "vaddfp") && !named("\"test_vaddfp128_1\"", "vaddfp"));
    assert!(named("#include \"table.inc\"\n", "vperm128"));
    assert!(named("Type3Opcode::MemWrite", "MemWrite") && !named("MemWrite", "MemWrite"));
    assert!(named("make_packet_type0(1)", "Type0"));
}

#[test]
fn a_test_can_name_operations_explicitly() {
    let mut repo = repo();
    let text = "// coverage-evidence: shader:vector:3\n// coverage-evidence: ppc:not_an_opcode\n";
    repo.overlay.insert("tests/audit.cpp".into(), text.into());
    let targets = [("audit".to_string(), ["tests/audit.cpp".to_string()].into())].into();
    let (found, problems) = evidence::discover(&repo, &scan().items, &targets);
    assert_eq!(found.keys().collect::<Vec<_>>(), ["shader:vector:3"]);
    assert_eq!((problems.len(), problems[0].severity), (1, "error"));
    assert_eq!(problems[0].id.as_deref(), Some("ppc:not_an_opcode"));
}

#[test]
fn test_names_built_by_cmake_are_understood() {
    let mut repo = repo();
    let text = r#"
# add_executable(commented_out x.cpp)
add_executable(plain a.cpp "sub/b.cpp")
add_test(NAME plain COMMAND plain)
add_executable(tool tool.cpp)
add_executable(cases cases.cpp)
foreach(case one two)
  add_test(NAME cases_${case} COMMAND cases ${case})
endforeach()
foreach(name IN ITEMS red
    green)
  xenon_add_standalone_test(xenon_${name}_tests ${name}_tests.cpp xenon_core)
endforeach()
function(add_generated name generator source)
  add_executable(make_${name} "gen/${generator}")
  set(generated "${DIR}/${name}.cpp")
  add_custom_command(
    OUTPUT "${generated}"
    COMMAND make_${name} "${generated}")
  add_executable(run_${name} "${source}" "${generated}")
  add_test(NAME run_${name} COMMAND run_${name})
endfunction()
add_generated(first g1.cpp r1.cpp)
add_generated(second g2.cpp r2.cpp)
"#;
    repo.overlay.insert("tests/audit/CMakeLists.txt".into(), text.into());
    let targets = manifest::ctest_targets(&repo).unwrap();
    let sources = |name: &str| targets.get(name).map(|s| s.iter().map(|p| p.trim_start_matches("tests/audit/")).collect::<Vec<_>>());
    assert_eq!(sources("plain"), Some(vec!["a.cpp", "sub/b.cpp"]));
    assert_eq!(sources("cases"), Some(vec!["cases.cpp"]));
    assert_eq!(sources("xenon_red_tests"), Some(vec!["red_tests.cpp"]));
    assert_eq!(sources("xenon_green_tests"), Some(vec!["green_tests.cpp"]));
    assert_eq!(sources("run_first"), Some(vec!["gen/g1.cpp", "r1.cpp"]));
    assert_eq!(sources("run_second"), Some(vec!["gen/g2.cpp", "r2.cpp"]));
    assert_eq!((sources("tool"), sources("commented_out")), (None, None));
}

#[test]
fn ctest_reports_and_logs_are_read() {
    use Outcome::*;
    let junit = r#"<testsuite><testcase name="a" status="run"/>
        <testcase name="b" status="fail"><failure message="Timeout"/></testcase>
        <testcase name="c" status="fail"><failure message="Failed"/></testcase>
        <testcase name="d" status="notrun"><skipped/></testcase>
        <testcase name="e"><error/></testcase><testcase name="a"><failure/></testcase></testsuite>"#;
    let read: Vec<_> = evidence::parse_junit(junit).unwrap().into_iter().collect();
    let expected = [("a", Failed), ("b", Timeout), ("c", Failed), ("d", NotRun), ("e", Failed)];
    assert_eq!(read, expected.map(|(n, o)| (n.to_string(), o)));
    assert!(evidence::parse_junit("<testsuite/>").unwrap_err().contains("no test cases"));
    assert!(evidence::parse_junit("<testsuite>").is_err());

    let log = "2026-10-09T17:00:13Z   1/3 Test   #1: xenon_a .....   Passed    0.01 sec\n\
               2026-10-09T17:07:17Z \x1b[31m 2/3 Test  #50: xenon_b ......***Failed    6.70 sec\x1b[0m\n\
               2026-10-09T17:23:08Z 3/3 Test #101: xenon_c ...***Timeout 900.01 sec\n\
               4/4 Test #102: xenon_d ...***Not Run   0.00 sec\n      Start  12: xenon_e\n";
    let read: Vec<_> = evidence::parse_ctest_log(log).into_iter().collect();
    let expected = [("xenon_a", Passed), ("xenon_b", Failed), ("xenon_c", Timeout), ("xenon_d", NotRun)];
    assert_eq!(read, expected.map(|(n, o)| (n.to_string(), o)));
}

#[test]
fn the_ci_gate_counts_every_case() {
    let count = |body: &str| evidence::count_junit(&format!("<testsuite>{body}</testsuite>"));
    assert_eq!(count(r#"<testcase name="one"/>"#), Ok((1, 0, 0)));
    assert_eq!(count(r#"<testcase name="one"><skipped/></testcase>"#), Ok((1, 0, 1)));
    assert_eq!(count(r#"<testcase name="one"><failure/></testcase><testcase name="two"/>"#), Ok((2, 1, 0)));
    assert!(count("").is_err());
}

#[test]
fn missing_results_are_carried_forward_but_never_invented() {
    let prior = json!({"ci": {"windows": {"commit": OTHER, "url": "u"}},
                       "test_results": {"t": {"windows": "passed", "linux": "passed"}}});
    let fresh = json!({"platforms": {"linux": {"unavailable": "pending"}, "windows": {"tests": {}}}});
    let (results, problems) = Results::resolve(Some(&fresh), Some(&prior));
    assert_eq!(results.tests["t"].keys().collect::<Vec<_>>(), [&"windows"]);
    assert_eq!(results.runs["windows"].commit, OTHER);
    assert!(!results.runs.contains_key("linux"));
    assert_eq!(problems.iter().map(|p| p.kind).collect::<Vec<_>>(), ["ci_unavailable", "ci_unavailable"]);
    assert!(results.passing("t").is_ok());
    assert_eq!(results.passing("u").unwrap_err().0, "ci_missing");

    // A fresh report replaces the old one completely.
    let fresh = json!({"platforms": {"windows": {"commit": COMMIT, "tests": {"u": "nonsense"}}}});
    let (results, _) = Results::resolve(Some(&fresh), Some(&prior));
    assert!(!results.tests.contains_key("t"));
    assert_eq!(results.tests["u"]["windows"], Outcome::Failed);
}

#[test]
fn results_from_another_commit_are_marked() {
    let mut mixed = passing();
    mixed["platforms"]["linux"]["commit"] = json!(OTHER);
    let stale: Vec<_> = scan().apply(COMMIT, Some(&mixed), None).problems.into_iter().filter(|p| p.kind == "ci_stale").collect();
    assert_eq!(stale.len(), 1);
    assert!(stale[0].detail.starts_with("linux"));
    assert!(!model().problems.iter().any(|p| p.kind == "ci_stale"));
}
