//! The written report and the picture shown in the project's README.

use crate::inventory::{Area, KERNEL_REFERENCE, XAM_REFERENCE};
use crate::model::{short, Counts, Model, State};
use std::fmt::Write;

pub const REPORT: &str = "README.md";
pub const SUMMARY: &str = "summary.svg";
pub const DASHBOARD: &str = "index.html";
pub const INVENTORY: &str = "inventory.json";
/// Every file a run produces, and all that is ever published.
pub const FILES: [&str; 4] = [REPORT, SUMMARY, DASHBOARD, INVENTORY];

/// Checked with the validator for the panel colour below: the three "works"
/// steps are one hue in even lightness steps, and gold stands apart from them.
pub fn color(state: State) -> &'static str {
    ["#d6caff", "#a387f5", "#7452d1", "#d28e05", "#d28e05", "#253146"][state as usize]
}

pub fn escape(text: &str) -> String {
    text.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;").replace('"', "&quot;")
}

/// Works with a limitation or only pretends to; drawn as one segment.
fn limited(counts: &Counts) -> usize {
    counts.get(State::Partial) + counts.get(State::Stub)
}

pub fn summary_svg(model: &Model) -> String {
    const WIDTH: usize = 1200;
    const ROW: usize = 92;
    let height = 128 + Area::ALL.len() * ROW + 62;
    let mut svg = String::new();
    let mut line = |text: String| {
        svg += &text;
        svg.push('\n');
    };
    let label = |x: usize, y: usize, size: usize, fill: &str, extra: &str, text: &str| {
        format!(r#"<text x="{x}" y="{y}" font-size="{size}" fill="{fill}"{extra}>{}</text>"#, escape(text))
    };
    let (ink, soft, end) = ("#eef0f8", "#b3bccd", r#" text-anchor="end""#);
    line(format!(
        r#"<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" height="{height}" viewBox="0 0 {WIDTH} {height}" role="img" aria-labelledby="title desc" font-family="system-ui, 'Segoe UI', sans-serif">"#
    ));
    line("<title id=\"title\">How much of the Xbox 360 Xenon implements</title>".into());
    let spoken: Vec<_> = Area::ALL
        .iter()
        .map(|area| {
            let counts = Counts::of(model.area(*area));
            format!("{}: {} of {} working", area.title(), counts.working(), counts.total())
        })
        .collect();
    line(format!("<desc id=\"desc\">{}</desc>", escape(&spoken.join(". "))));
    line(format!(r##"<rect width="{WIDTH}" height="{height}" rx="14" fill="#121927"/>"##));
    line(label(36, 54, 27, ink, r#" font-weight="650""#, "How much of the Xbox 360 Xenon implements"));
    line(label(36, 84, 15, soft, "", "Counted from the source code and test results. This does not say which games run."));
    line(label(WIDTH - 36, 54, 13, soft, end, &format!("at {}", model.commit.get(..7).unwrap_or("unknown"))));

    for (index, area) in Area::ALL.into_iter().enumerate() {
        let counts = Counts::of(model.area(area));
        let y = 128 + index * ROW;
        line(label(36, y, 17, ink, r#" font-weight="600""#, area.title()));
        let total = format!("{} of {} working ({})", counts.working(), counts.total(), counts.percent(counts.working()));
        line(label(WIDTH - 36, y, 15, ink, end, &total));
        // Missing is the empty track, so only what exists is drawn on it.
        let (left, track) = (36.0, (WIDTH - 72) as f64);
        line(format!(r#"<rect x="{left}" y="{}" width="{track}" height="16" rx="4" fill="{}"/>"#, y + 12, color(State::Missing)));
        let segments = [
            (State::Verified, "verified", counts.get(State::Verified)),
            (State::Tested, "tested", counts.get(State::Tested)),
            (State::Implemented, "implemented", counts.get(State::Implemented)),
            (State::Partial, "partial or stub", limited(&counts)),
        ];
        let (mut done, mut chips) = (0usize, Vec::new());
        for (state, name, count) in segments {
            chips.push(format!("{count} {name}"));
            if count == 0 {
                continue;
            }
            let at = |n: usize| track * n as f64 / counts.total() as f64;
            let gap = if done + count < counts.total() { 2.0 } else { 0.0 };
            let width = (at(done + count) - at(done) - gap).max(2.0);
            line(format!(
                r#"<rect x="{:.1}" y="{}" width="{width:.1}" height="16" rx="2" fill="{}"><title>{}: {count} {name}</title></rect>"#,
                left + at(done),
                y + 12,
                color(state),
                escape(area.title())
            ));
            done += count;
        }
        chips.push(format!("{} missing", counts.get(State::Missing)));
        line(label(36, y + 47, 13, soft, "", &chips.join("   ·   ")));
    }
    let legend = [
        (State::Verified, "Verified by review"),
        (State::Tested, "Tested"),
        (State::Implemented, "Implemented"),
        (State::Partial, "Partial or stub"),
        (State::Missing, "Missing"),
    ];
    for (index, (state, name)) in legend.into_iter().enumerate() {
        let (x, y) = (36 + index * 190, height - 32);
        line(format!(r##"<rect x="{x}" y="{}" width="13" height="13" rx="3" fill="{}" stroke="#6c7a94" stroke-width="0.5"/>"##, y - 11, color(state)));
        line(label(x + 21, y, 14, soft, "", name));
    }
    line("</svg>".into());
    svg
}

fn counts_row(name: &str, counts: &Counts) -> String {
    let mut row = format!("| {name} | {} | {} ({}) |", counts.total(), counts.working(), counts.percent(counts.working()));
    State::ALL.into_iter().for_each(|state| write!(row, " {} |", counts.get(state)).unwrap());
    row + "\n"
}

fn table_head(first: &str) -> String {
    let states: Vec<_> = State::ALL.iter().map(|s| s.label()).collect();
    format!("| {first} | Known | Working | {} |\n| --- |{}\n", states.join(" | "), " ---: |".repeat(states.len() + 2))
}

pub fn report_md(model: &Model) -> String {
    let mut out = String::from("# How much of the Xbox 360 Xenon implements\n\n![Coverage summary](summary.svg)\n\n");
    let _ = writeln!(out, "Measured at `{}` by `tools/coverage`. These files are generated; do not edit them.\n", short(&model.commit));
    out += "This counts operations, not games. Most games use a small part of the kernel and system functions, so a low number there does not mean a game will not run, and a high number does not mean it will.\n\n";
    out += &table_head("Area");
    for area in Area::ALL {
        out += &counts_row(area.title(), &Counts::of(model.area(area)));
    }
    out += "\n**Working** is verified, tested and implemented together.\n\n";
    for state in State::ALL {
        let _ = writeln!(out, "- **{}**: {}.", state.label(), state.meaning());
    }
    out += "\nOnly *verified* involves a person's judgement. The other states come from scanning the source and reading CI results, so *tested* means a passing test names the operation, not that the test covers all of it.\n\n## What each total counts\n\n";
    for area in Area::ALL {
        let _ = writeln!(out, "- **{}**: {}.", area.title(), area.scope());
    }
    let _ = writeln!(out, "\nThe export lists are pinned research tables from the Xenia project (`{KERNEL_REFERENCE}` and `{XAM_REFERENCE}`), not Microsoft documentation.\n");

    out += "## By group\n";
    for area in Area::ALL {
        let _ = write!(out, "\n### {}\n\n{}", area.title(), table_head("Group"));
        for (group, rows) in model.groups(area) {
            out += &counts_row(group, &Counts::of(rows));
        }
    }

    out += "\n## Test results used\n\n";
    if model.results.runs.is_empty() {
        out += "None were available.\n";
    }
    for (platform, run) in &model.results.runs {
        let _ = writeln!(out, "- {platform}: [run at `{}`]({})", short(&run.commit), run.url);
    }

    out += "\n## Problems\n\n";
    if model.problems.is_empty() {
        out += "None.\n";
    }
    for problem in &model.problems {
        let _ = writeln!(out, "- **{}**: {problem}", problem.severity);
    }

    let limited: Vec<_> = model.rows.iter().filter(|r| matches!(r.state, State::Partial | State::Stub)).collect();
    let _ = write!(out, "\n## Known limitations ({})\n\n", limited.len());
    for row in limited {
        let note = row.review.as_ref().and_then(|e| e.fields.get("note")).and_then(|n| n.as_str());
        let _ = writeln!(out, "- `{}` ({}): {}", row.item.name, row.state.id(), note.unwrap_or(&row.signal.detail));
    }

    let ready: Vec<_> = model.ready_for_review().collect();
    let _ = write!(out, "\n## Ready for review ({})\n\nThese are implemented and named by a passing test. Checking that the test proves the behaviour, then adding an entry to `tools/coverage/coverage.json`, turns them into *verified*.\n\n", ready.len());
    for area in Area::ALL {
        let names: Vec<_> = ready.iter().filter(|r| r.item.area == area).map(|r| format!("`{}`", r.item.name)).collect();
        if !names.is_empty() {
            let _ = writeln!(out, "<details><summary>{} ({})</summary>\n\n{}\n\n</details>\n", area.title(), names.len(), names.join(", "));
        }
    }
    out
}
