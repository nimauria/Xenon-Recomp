//! The self-contained interactive page.

use crate::inventory::Area;
use crate::model::{Model, State};
use crate::report::color;
use serde_json::{json, Value};

const PAGE: &str = include_str!("dashboard.html");

pub fn html(model: &Model) -> String {
    let areas: Vec<_> = Area::ALL
        .iter()
        .map(|area| json!({"id": area.id(), "title": area.title(), "scope": area.scope()}))
        .collect();
    let states: Vec<_> = State::ALL
        .iter()
        .map(|s| json!({"id": s.id(), "label": s.label(), "meaning": s.meaning(), "color": color(*s), "works": s.works()}))
        .collect();
    let rows: Vec<Value> = model
        .rows
        .iter()
        .map(|row| {
            let note = row.review.as_ref().and_then(|e| e.fields.get("note")).cloned().unwrap_or_default();
            json!([row.item.area as usize, row.item.group, row.item.name, row.state as usize, row.item.source,
                   row.signal.detail, row.tests, note])
        })
        .collect();
    let data = json!({"commit": model.commit, "areas": areas, "states": states, "rows": rows});
    // `</script>` inside a string would end the script early.
    PAGE.replace("/*DATA*/null", &data.to_string().replace("</", "<\\/"))
}
