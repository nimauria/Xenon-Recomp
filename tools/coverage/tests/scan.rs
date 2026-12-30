//! Listing operations and reading what the source has for them.

mod common;
use common::*;
use std::collections::BTreeSet;
use xenon_coverage::inventory::{self, Area};
use xenon_coverage::signals::{self, Kind};

const CATALOG: &str = inventory::PPC_CATALOG;
const TIME: &str = "src/xbox/exports/xboxkrnl_time_exports.cpp";
const SYNC: &str = "src/xbox/exports/xboxkrnl_sync_exports.cpp";

#[track_caller]
fn fails<T: std::fmt::Debug>(result: Result<T, String>, with: &str) {
    let problem = result.unwrap_err();
    assert!(problem.contains(with), "expected \"{with}\" in: {problem}");
}

#[test]
fn every_area_lists_its_operations_once() {
    let items = &scan().items;
    assert_eq!(items.iter().map(|i| &i.id).collect::<BTreeSet<_>>().len(), items.len());
    let count = |area| items.iter().filter(|i| i.area == area).count();
    // Exports are counted against the whole console library, not only what
    // Xenon happens to register.
    let kernel = inventory::load_reference(&repo(), inventory::KERNEL_REFERENCE).unwrap();
    let xam = inventory::load_reference(&repo(), inventory::XAM_REFERENCE).unwrap();
    assert_eq!(count(Area::Kernel), kernel.exports.len());
    assert_eq!(count(Area::Xam), xam.exports.len());
    assert_eq!((kernel.exports.len(), xam.exports.len()), (922, 1735));
    assert!(count(Area::Ppc) > 400 && count(Area::Shader) > 90 && count(Area::Pm4) > 40);
}

#[test]
fn a_new_instruction_is_listed_and_an_unreadable_one_is_an_error() {
    let more = repo_with(CATALOG, |t| t.to_string() + "\nX(0x12345678u, \"audit_new_opcode\", D, Integer, General)\n");
    let items = inventory::list(&more).unwrap();
    assert_eq!(items.len(), scan().items.len() + 1);
    assert!(items.iter().any(|i| i.id == "ppc:audit_new_opcode"));
    let broken = repo_with(CATALOG, |t| t.to_string() + "\nX(12, audit_new_opcode)\n");
    fails(inventory::list(&broken), "cannot read");
    let twice = repo_with(CATALOG, |t| t.to_string() + "\nX(0x12345678u, \"addi\", D, Integer, General)\n");
    fails(inventory::list(&twice), "ppc:addi is listed twice");
}

#[test]
fn kernel_registrations_are_read_from_every_form() {
    let rows = inventory::kernel_registrations(&repo()).unwrap();
    // A table row, a descriptor in a file of its own, two descriptors the
    // previous tool missed, and an audio export.
    for name in ["KeQuerySystemTime", "KeBugCheckEx", "DbgPrint", "XMACreateContext", "ExCreateThread"] {
        assert!(rows.contains_key(name), "{name}");
    }
    let added = repo_with(SYNC, |t| t.to_string() + "\n{0x0FFFu, \"AuditNewExport\"},\n");
    assert_eq!(inventory::kernel_registrations(&added).unwrap().len(), rows.len() + 1);
    fails(inventory::list(&added), "disagree with the export reference");
    let malformed = repo_with(SYNC, |t| t.replace("{0x0D1u, \"NtCreateEvent\"}", "{0x0D1u, \"NtCreateEvent\";"));
    fails(inventory::kernel_registrations(&malformed), "cannot read");
}

#[test]
fn contradicting_kernel_registrations_are_errors() {
    let twice = repo_with(TIME, |t| t.to_string() + "\n{0x0FFFu, \"KeQuerySystemTime\", nullptr},\n");
    fails(inventory::kernel_registrations(&twice), "two different ordinals");
    let shared = repo_with(TIME, |t| t.to_string() + "\n{0x0A8u, \"AuditOther\", nullptr},\n");
    fails(inventory::kernel_registrations(&shared), "is registered as both");
    let audio = repo_with("src/audio/exports.cpp", |t| {
        t.replace("add(\"XAudioRenderDriverInitialize\",", "add(\"WrongAudioName\",")
    });
    fails(inventory::kernel_registrations(&audio), "another export's ordinal");
    let diagnostic = repo_with("src/xbox/export_metadata.cpp", |t| {
        t.replace("0x012Cu, \"RtlInitAnsiString\"", "0x0129u, \"RtlInitAnsiString\"")
    });
    fails(inventory::kernel_registrations(&diagnostic), "diagnostic name table disagrees");
}

#[test]
fn references_must_be_pinned_sorted_and_free_of_repeats() {
    let path = inventory::KERNEL_REFERENCE;
    let first = "{\"ordinal\": 1, \"name\": \"DbgBreakPoint\", \"kind\": \"function\"}";
    let text = repo().read(path).unwrap();
    let start = text.find("\"exports\"").unwrap();
    let with = |provenance: &str, rows: &str| {
        let text = format!("{}\"exports\": [{rows}]}}", text[..start].replace("997d0555dbd6358dffd2950097424993763051af", provenance));
        let mut repo = repo();
        repo.overlay.insert(path.into(), text);
        inventory::load_reference(&repo, path)
    };
    let commit = "997d0555dbd6358dffd2950097424993763051af";
    assert_eq!(with(commit, first).unwrap().exports.len(), 1);
    fails(with("unversioned", first), "pinned to a commit");
    fails(with(commit, ""), "no exports");
    for second in [
        first.to_string(),
        first.replace(": 1", ": 2"),
        first.replace(": 1", ": \"2\"").replace("DbgBreakPoint", "Other"),
        first.replace(": 1", ": 2").replace("DbgBreakPoint", "Other").replace("function", "unknown"),
        first.replace(": 1", ": 70000").replace("DbgBreakPoint", "Other"),
    ] {
        assert!(with(commit, &format!("{first}, {second}")).is_err(), "{second}");
    }
}

#[test]
fn registrations_must_match_the_reference() {
    let reference = inventory::load_reference(&repo(), inventory::KERNEL_REFERENCE).unwrap();
    let rows = inventory::kernel_registrations(&repo()).unwrap();
    inventory::check_against_reference(&rows, &reference).unwrap();
    let (ordinal, path) = rows["RtlInitAnsiString"].clone();
    let wrong_kind = "src/kernel_variables.cpp".to_string();
    for (name, changed) in [
        ("RtlInitAnsiString", (ordinal + 1, path.clone())),
        ("RtlInitAnsiString", (ordinal, wrong_kind)),
        ("NonexistentKernelExport", (0xFFFF, path)),
    ] {
        let mut rows = rows.clone();
        rows.insert(name.into(), changed);
        fails(inventory::check_against_reference(&rows, &reference), name);
    }
}

#[test]
fn gpu_commands_are_grouped_by_what_handles_them() {
    let groups = inventory::pm4_groups(&repo().read(inventory::COMMAND_PROCESSOR).unwrap()).unwrap();
    for (name, group) in [
        ("DrawIndx", "Drawing"),
        ("ImLoad", "Shaders"),
        ("ImLoadImmediate", "Shaders"),
        ("SetShaderConstants", "Shaders"),
        ("SetConstant2", "State"),
        ("RegRmw", "State"),
        ("WaitRegMem", "Synchronisation"),
        ("EventWrite", "Events"),
    ] {
        assert_eq!(groups.get(name), Some(&group), "{name}");
    }
    assert!(!groups.contains_key("Nop"));
}

#[test]
fn signals_say_what_the_source_has() {
    let signals = &scan().signals;
    let kind = |id: &str| signals.get(id).unwrap_or_else(|| panic!("{id}")).kind;
    assert_eq!(kind("kernel:time:KeDelayExecutionThread"), Kind::Partial);
    assert_eq!(kind("kernel:crypto:XeKeysConsolePrivateKeySign"), Kind::Stub);
    assert_eq!(kind("kernel:registered:_snprintf"), Kind::Implemented);
    assert_eq!(kind("shader:vector:0"), Kind::Implemented);
    assert_eq!(kind("shader:texture:16"), Kind::Missing);
    // Two labels, each with a comment, share the code below them.
    assert_eq!(kind("shader:texture:17"), Kind::Partial);
    assert_eq!(kind("shader:texture:18"), Kind::Partial);
    assert_eq!(kind("pm4:type3:MemWrite"), Kind::Implemented);
    assert_eq!(kind("pm4:type3:MemWriteCounter"), Kind::Missing);
    assert!(signals["ppc:addi"].detail.contains("src/cpu/ppc/lifter/integer.cpp"));
    // Handled by family, and still found.
    assert!(signals["ppc:vaddubm"].detail.contains("vadd* family"), "{}", signals["ppc:vaddubm"].detail);
    // The registration's own words are kept.
    assert!(signals["kernel:registered:RtlUnwind"].detail.contains("no real unwind engine"));
    let missing = scan().items.iter().find(|i| i.area == Area::Kernel && i.source.is_empty()).unwrap();
    assert_eq!(kind(&missing.id), Kind::Missing);
}

#[test]
fn an_instruction_nothing_handles_is_missing() {
    let more = repo_with(CATALOG, |t| t.to_string() + "\nX(0x12345678u, \"zz_unhandled\", D, Integer, General)\n");
    let items = inventory::list(&more).unwrap();
    assert_eq!(signals::scan(&more, &items).unwrap()["ppc:zz_unhandled"].kind, Kind::Missing);
}

#[test]
fn helper_calls_and_their_notes_are_read() {
    let mut repo = repo();
    let path = "src/xam/audit_exports.cpp".to_string();
    repo.overlay.insert(
        path.clone(),
        r#"
constexpr const char* kSharedNote = "shared "
                                    "limit";
bool ok = add_export(registry, ordinal::AuditOne, "AuditOne",
                     [net](Context& context) {  // a comment, with ")" and (
                       log("text, with ) and \" inside", ')');
                       return finish(context, f(1, 2));
                     });
ok = add_export(registry, ordinal::AuditTwo, "AuditTwo", handler, "one \"quoted\" " "limit") && ok;
ok = add_export(registry, ordinal::AuditThree, "AuditThree", &handler, kSharedNote) && ok;
ok = add_export(registry, ordinal::AuditFour, "AuditFour", handler, nullptr) && ok;
"#
        .into(),
    );
    let found = signals::declarations(&repo, &[path]).unwrap();
    let read = |name: &str| (found[name].handler.as_str(), found[name].limit, found[name].note.as_str());
    assert_eq!(read("AuditOne"), ("lambda", None, ""));
    assert_eq!(read("AuditTwo"), ("handler", Some(Kind::Partial), "one \"quoted\" limit"));
    assert_eq!(read("AuditThree"), ("handler", Some(Kind::Partial), "shared limit"));
    assert_eq!(read("AuditFour"), ("handler", None, ""));
}

#[test]
fn the_scan_is_compared_with_the_built_program() {
    let head = "library\tordinal\tname\tkind\trequirement\tpartial\tnote\n[XenonSession] text\n";
    let compare = |rows: &str| signals::compare_with_registry(&repo(), &format!("{head}{rows}"));
    let time = "xboxkrnl.exe\t132\tKeQuerySystemTime\tfunction\trequired\t0\t\r\n";
    let partial = "xboxkrnl\t309\tRtlUnwind\tfunction\trequired\t1\tno-op\n";
    let ordinal = inventory::kernel_registrations(&repo()).unwrap();
    let good = time.replace("132", &ordinal["KeQuerySystemTime"].0.to_string())
        + &partial.replace("309", &ordinal["RtlUnwind"].0.to_string());
    assert_eq!(compare(&good).unwrap(), Vec::<String>::new());
    assert!(compare("xam\t9999\tXamAuditUnknown\tfunction\trequired\t0\t\n").unwrap()[0].contains("does not find it"));
    assert!(compare(&good.replace("required\t0", "required\t1")).unwrap()[0].contains("limitation the scan misses"));
    assert!(compare(&good.replace("required\t1", "required\t0")).unwrap()[0].contains("has no limitation"));
    fails(compare(""), "holds no exports");
}

#[test]
fn paths_cannot_leave_the_repository() {
    for path in ["../secret", "src/../../secret", "/etc/passwd", "C:/Windows/win.ini", "src\\..\\x"] {
        fails(repo().read(path), "escapes repository");
    }
}
