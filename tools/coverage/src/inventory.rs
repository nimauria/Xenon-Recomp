//! The list of operations Xenon is measured against.
//!
//! Kernel and XAM exports come from pinned tables of everything the console
//! exports, so an export Xenon lacks still counts. CPU instructions, shader
//! forms and GPU packets come from Xenon's own decoder tables.

use crate::repo::{re, Repo};
use crate::Result;
use serde_json::Value;
use std::collections::{BTreeMap, BTreeSet};

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum Area {
    Kernel,
    Xam,
    Ppc,
    Shader,
    Pm4,
}

impl Area {
    pub const ALL: [Area; 5] = [Area::Kernel, Area::Xam, Area::Ppc, Area::Shader, Area::Pm4];

    pub fn id(self) -> &'static str {
        ["kernel", "xam", "ppc", "shader", "pm4"][self as usize]
    }

    pub fn title(self) -> &'static str {
        ["Kernel functions", "System (XAM) functions", "CPU instructions", "Shader instructions", "GPU commands"]
            [self as usize]
    }

    /// What the total for this area counts.
    pub fn scope(self) -> &'static str {
        [
            "every known xboxkrnl.exe export",
            "every known xam.xex export",
            "every PowerPC and VMX128 instruction in the decoder",
            "every Xenos control-flow, ALU and fetch form in the shader translator",
            "every PM4 packet type and command in the GPU headers",
        ][self as usize]
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct Item {
    pub id: String,
    pub area: Area,
    pub group: String,
    pub name: String,
    /// Where Xenon declares it; empty for an export Xenon does not register.
    pub source: String,
    /// Ordinal, bit pattern or enum value: stays the same when a name changes.
    pub key: String,
}

#[derive(Clone, Debug)]
pub struct Export {
    pub ordinal: u32,
    pub name: String,
    pub variable: bool,
}

/// A pinned table of a console library's exports.
#[derive(Clone, Debug)]
pub struct Reference {
    pub commit: String,
    pub url: String,
    pub exports: Vec<Export>,
}

pub const KERNEL_REFERENCE: &str = "tools/coverage/reference/xenia_xboxkrnl_997d055.json";
pub const XAM_REFERENCE: &str = "tools/coverage/reference/xenia_xam_997d055.json";
pub const PPC_CATALOG: &str = "src/cpu/ppc/decoder/opcode_catalog.inc";
pub const SHADER_HEADER: &str = "include/xenon/gpu/shader.hpp";
pub const SHADER_TRANSLATION: &str = "src/graphics/xenos/shader_translation.cpp";
pub const SHADER_DECODER: &str = "src/graphics/xenos/shader_decoder.cpp";
pub const GPU_TYPES: &str = "include/xenon/gpu/types.hpp";
pub const COMMAND_PROCESSOR: &str = "src/graphics/xenos/command_processor.cpp";
const XAM_ORDINALS: &str = "include/xenon/xam/xam_exports.hpp";
const AUDIO_EXPORTS: &str = "src/audio/exports.cpp";

/// Registered export name -> (ordinal, file that registers it).
pub type Registrations = BTreeMap<String, (u32, String)>;

pub fn hex(text: &str) -> Result<u32> {
    let digits = text.trim_start_matches("0x").trim_start_matches("0X");
    u32::from_str_radix(digits, if digits.len() < text.len() { 16 } else { 10 }).map_err(|e| format!("bad number {text}: {e}"))
}

pub fn load_reference(repo: &Repo, path: &str) -> Result<Reference> {
    let raw: Value = serde_json::from_str(&repo.read(path)?).map_err(|e| format!("cannot load {path}: {e}"))?;
    let commit = raw["provenance"]["commit"].as_str().unwrap_or_default().to_string();
    let url = raw["provenance"]["source"].as_str().unwrap_or_default().to_string();
    if raw["schema"].as_u64() != Some(1) || !re("^[0-9a-f]{40}$").is_match(&commit) || !url.contains(&commit) {
        return Err(format!("{path} requires schema 1 and a source pinned to a commit"));
    }
    let rows = raw["exports"].as_array().filter(|rows| !rows.is_empty()).ok_or(format!("{path} has no exports"))?;
    let (mut exports, mut names, mut previous) = (Vec::new(), BTreeSet::new(), 0);
    for row in rows {
        let ordinal = row["ordinal"].as_u64().filter(|n| *n > previous && *n <= 0xFFFF);
        let name = row["name"].as_str().filter(|n| re(r"^[A-Za-z_]\w*$").is_match(n));
        let kind = row["kind"].as_str().filter(|k| matches!(*k, "function" | "variable"));
        let (Some(ordinal), Some(name), Some(kind)) = (ordinal, name, kind) else {
            return Err(format!("{path}: invalid, unsorted or repeated entry {row}"));
        };
        if !names.insert(name) {
            return Err(format!("{path}: {name} is listed twice"));
        }
        previous = ordinal;
        exports.push(Export { ordinal: ordinal as u32, name: name.into(), variable: kind == "variable" });
    }
    Ok(Reference { commit, url, exports })
}

pub fn kernel_sources(repo: &Repo) -> Vec<String> {
    let mut paths = repo.files("src/xbox/exports", &[".cpp"]);
    paths.extend(repo.files("src/core/session/exports", &[".cpp"]));
    paths
}

pub fn xam_sources(repo: &Repo) -> Vec<String> {
    let mut paths = repo.files("src/xam", &[".cpp"]);
    paths.extend(repo.files("src/input", &[".cpp"]));
    paths.extend(repo.files("src/core/session/exports", &[".cpp"]));
    paths
}

struct Registrar {
    rows: Registrations,
    names: BTreeMap<u32, String>,
}

impl Registrar {
    fn new() -> Self {
        Self { rows: BTreeMap::new(), names: BTreeMap::new() }
    }

    fn add(&mut self, name: &str, ordinal: u32, path: &str) -> Result<()> {
        if self.rows.get(name).is_some_and(|row| row.0 != ordinal) {
            return Err(format!("{name} is registered with two different ordinals (second in {path})"));
        }
        let owner = self.names.entry(ordinal).or_insert_with(|| name.to_string());
        if owner != name {
            return Err(format!("ordinal 0x{ordinal:X} is registered as both {owner} and {name}"));
        }
        self.rows.entry(name.to_string()).or_insert_with(|| (ordinal, path.to_string()));
        Ok(())
    }
}

/// xboxkrnl exports Xenon registers, read from its source.
pub fn kernel_registrations(repo: &Repo) -> Result<Registrations> {
    let mut found = Registrar::new();
    let row = re(r#"\{\s*(0x[0-9A-Fa-f]+)u?\s*,\s*"([A-Za-z_]\w*)"\s*[,}]"#);
    let row_start = re(r#"\{\s*0x[0-9A-Fa-f]+u?\s*,\s*""#);
    let direct = re(concat!(
        r#"(\w+)\.library\s*=\s*"xboxkrnl(?:\.exe)?"\s*;\s*(\w+)\.name\s*=\s*"([A-Za-z_]\w*)"\s*;"#,
        r#"\s*(\w+)\.ordinal\s*=\s*(0x[0-9A-Fa-f]+)u?\s*;"#
    ));
    for path in kernel_sources(repo) {
        let text = repo.read(&path)?;
        let rows: Vec<_> = row.captures_iter(&text).collect();
        if rows.len() != row_start.find_iter(&text).count() {
            return Err(format!("{path} has an export table row this tool cannot read"));
        }
        for m in rows {
            found.add(&m[2], hex(&m[1])?, &path)?;
        }
        for m in direct.captures_iter(&text).filter(|m| m[1] == m[2] && m[2] == m[4]) {
            found.add(&m[3], hex(&m[5])?, &path)?;
        }
    }

    let audio = repo.read(AUDIO_EXPORTS)?;
    let constants: BTreeMap<&str, &str> = re(r"constexpr std::uint32_t (\w+) = (0x[0-9A-Fa-f]+);")
        .captures_iter(&audio)
        .map(|m| (m.get(1).unwrap().as_str(), m.get(2).unwrap().as_str()))
        .collect();
    let calls: Vec<_> =
        re(r#"(?:add|get_context_field)\(\s*"(\w+)"\s*,\s*ordinal::(\w+)"#).captures_iter(&audio).collect();
    if calls.is_empty() || calls.len() != constants.len() {
        return Err("audio export declarations and registrations differ".into());
    }
    for m in calls {
        let ordinal = constants.get(&m[2]).filter(|_| m[1] == m[2]);
        let ordinal = ordinal.ok_or(format!("audio export {} is registered with another export's ordinal", &m[1]))?;
        found.add(&m[1], hex(ordinal)?, AUDIO_EXPORTS)?;
    }

    // A second, smaller table names some exports for diagnostics. It must agree.
    let metadata = repo.read("src/xbox/export_metadata.cpp")?;
    let sample: Vec<_> =
        re(r#"\{"xboxkrnl\.exe",\s*(0x[0-9A-Fa-f]+)u,\s*"([A-Za-z_]\w*)",\s*ExportKind::Function\}"#)
            .captures_iter(&metadata)
            .collect();
    if sample.is_empty() {
        return Err("the kernel diagnostic name table is missing".into());
    }
    for m in sample {
        if found.rows.get(&m[2]).map(|row| row.0) != Some(hex(&m[1])?) {
            return Err(format!("the kernel diagnostic name table disagrees with the registration of {}", &m[2]));
        }
    }
    Ok(found.rows)
}

/// xam.xex exports Xenon registers: an export counts when its name and its
/// ordinal constant are both used by a registering source file.
pub fn xam_registrations(repo: &Repo) -> Result<Registrations> {
    let header = repo.read(XAM_ORDINALS)?;
    let mut declared = BTreeMap::new();
    for m in re(r"constexpr std::uint32_t (\w+)\s*=\s*(0x[0-9A-Fa-f]+)u?;").captures_iter(&header) {
        declared.insert(m[1].to_string(), hex(&m[2])?);
    }
    let mut found = Registrar::new();
    for path in xam_sources(repo) {
        let text = repo.read(&path)?;
        let names: BTreeSet<_> = re(r#""([A-Za-z_]\w*)""#).captures_iter(&text).map(|m| m[1].to_string()).collect();
        for m in re(r"\bordinal::([A-Za-z_]\w*)").captures_iter(&text) {
            if let (true, Some(ordinal)) = (names.contains(&m[1]), declared.get(&m[1])) {
                found.add(&m[1], *ordinal, &path)?;
            }
        }
    }
    if found.rows.is_empty() {
        return Err("no XAM export registrations found".into());
    }
    Ok(found.rows)
}

fn is_variable(path: &str) -> bool {
    path.ends_with("kernel_variables.cpp")
}

/// Every registration must match the reference's name, ordinal and kind.
pub fn check_against_reference(rows: &Registrations, reference: &Reference) -> Result<()> {
    let by_name: BTreeMap<_, _> = reference.exports.iter().map(|e| (e.name.as_str(), e)).collect();
    let wrong: Vec<_> = rows
        .iter()
        .filter(|(name, (ordinal, path))| {
            by_name.get(name.as_str()).is_none_or(|e| e.ordinal != *ordinal || e.variable != is_variable(path))
        })
        .map(|(name, (ordinal, path))| format!("{name} at 0x{ordinal:04X} ({path})"))
        .collect();
    if wrong.is_empty() {
        return Ok(());
    }
    Err(format!("registrations disagree with the export reference: {}", wrong.join("; ")))
}

fn first_match<'a>(name: &str, table: &[(&str, &'a str)], other: &'a str) -> &'a str {
    table.iter().find(|(prefix, _)| name.starts_with(prefix)).map_or(other, |(_, group)| group)
}

pub fn kernel_group(name: &str, variable: bool) -> &'static str {
    if variable {
        return "Variables";
    }
    first_match(
        name,
        &[
            ("Rtl", "Runtime library"),
            ("KeTls", "Thread storage"),
            ("Ke", "Threads and timing"),
            ("Kf", "Threads and timing"),
            ("Ki", "Threads and timing"),
            ("Nt", "Files and objects"),
            ("Io", "Files and objects"),
            ("Stfs", "Files and objects"),
            ("Ex", "Executive"),
            ("Ob", "Files and objects"),
            ("Xex", "Modules"),
            ("Vd", "Video"),
            ("Mm", "Memory"),
            ("XeCrypt", "Cryptography"),
            ("XeKeys", "Cryptography"),
            ("Xma", "Audio"),
            ("XMA", "Audio"),
            ("XAudio", "Audio"),
            ("Dbg", "Debugging"),
            ("Usbd", "Devices"),
            ("Hal", "Devices"),
            ("Nic", "Devices"),
            ("Wifi", "Devices"),
            ("Etx", "Devices"),
            ("Drv", "Devices"),
            ("Mtpd", "Devices"),
            ("Hid", "Devices"),
        ],
        "Other",
    )
}

pub fn xam_group(name: &str) -> &'static str {
    first_match(
        name,
        &[
            ("NetDll_", "Networking"),
            ("XNet", "Networking"),
            ("XamNetwork", "Networking"),
            ("Upnp", "Networking"),
            ("Curl", "Networking"),
            ("XamBackground", "Background downloads"),
            ("XamFitness", "Fitness"),
            ("Rtl", "Runtime library"),
            ("XamUser", "Users and profiles"),
            ("XamProfile", "Users and profiles"),
            ("XamReadTile", "Users and profiles"),
            ("XamContent", "Saved and downloaded content"),
            ("XamShow", "System screens"),
            ("XamIsUI", "System screens"),
            ("XamApp", "System screens"),
            ("XamInput", "Controllers"),
            ("XamNotify", "Notifications"),
            ("XNotify", "Notifications"),
            ("XamVoice", "Voice"),
            ("XamSession", "Online sessions"),
            ("XamParty", "Online sessions"),
            ("XMsg", "Messages between programs"),
            ("XamLoader", "Starting programs"),
            ("XamTask", "Background tasks"),
            ("XamAvatar", "Avatars"),
            ("XamNui", "Kinect"),
            ("Nui", "Kinect"),
            ("Xui", "Dashboard interface library"),
            ("XamXlfs", "Online services"),
            ("XamHttp", "Online services"),
            ("Xam", "Other system functions"),
        ],
        "Other",
    )
}

/// `(name, value)` rows of an enum whose values are all written out.
pub fn enum_values(repo: &Repo, path: &str, name: &str) -> Result<Vec<(String, u32)>> {
    let text = repo.read(path)?;
    let start = text.find(&format!("enum class {name}")).ok_or(format!("enum {name} missing from {path}"))?;
    let body = &text[start..];
    let body = &body[..body.find("};").ok_or(format!("enum {name} in {path} has no end"))?];
    let mut rows = Vec::new();
    for m in re(r"(?m)^\s*(\w+)\s*=\s*(0x[0-9A-Fa-f]+|\d+)\s*,").captures_iter(body) {
        rows.push((m[1].to_string(), hex(&m[2])?));
    }
    if rows.is_empty() {
        return Err(format!("enum {name} in {path} has no explicit rows"));
    }
    Ok(rows)
}

fn exports(rows: &Registrations, reference: &Reference, area: Area) -> Vec<Item> {
    let item = |export: &Export| {
        let name = export.name.clone();
        let source = rows.get(&name).map(|row| row.1.clone()).unwrap_or_default();
        // These identifiers are the ones reviewed entries already use.
        let id = match area {
            Area::Xam => format!("xam:{name}"),
            _ if source.is_empty() => format!("kernel:missing:{name}"),
            _ if source.ends_with("xboxkrnl_time_exports.cpp") => format!("kernel:time:{name}"),
            _ if name.starts_with("XeKeysConsole") => format!("kernel:crypto:{name}"),
            _ => format!("kernel:registered:{name}"),
        };
        let group = if area == Area::Xam { xam_group(&name) } else { kernel_group(&name, export.variable) };
        Item { id, area, group: group.into(), name, source, key: format!("ordinal:0x{:04X}", export.ordinal) }
    };
    reference.exports.iter().map(item).collect()
}

fn capture<'t>(pattern: &str, text: &'t str, what: &str) -> Result<regex::Captures<'t>> {
    re(pattern).captures(text).ok_or(format!("{what} is not where this tool expects it"))
}

/// The body of the last `switch (fetch.opcode)` in the shader translator.
pub fn fetch_switch(lower: &str) -> Result<&str> {
    let found = re(r"(?s)switch \(fetch\.opcode\)\s*\{(.*?)\n\s*default:").captures_iter(lower).last();
    found.and_then(|m| m.get(1)).map(|m| m.as_str()).ok_or("the texture fetch switch is missing".into())
}

pub fn list(repo: &Repo) -> Result<Vec<Item>> {
    let mut items = Vec::new();
    let mut push = |area: Area, id: String, group: &str, name: &str, source: &str, key: String| {
        items.push(Item { id, area, group: group.into(), name: name.into(), source: source.into(), key });
    };

    let catalog = repo.read(PPC_CATALOG)?;
    let rows: Vec<_> = re(r#"(?m)^X\((0x[0-9A-Fa-f]+)u,\s*"([^"]+)",\s*\w+,\s*(\w+),\s*\w+\)"#)
        .captures_iter(&catalog)
        .collect();
    if rows.is_empty() || rows.len() != re(r"(?m)^X\(").find_iter(&catalog).count() {
        return Err("the PowerPC instruction catalog has a row this tool cannot read".into());
    }
    for m in rows {
        let group = re("([a-z])([A-Z])").replace_all(&m[3], "$1 $2").to_string();
        push(Area::Ppc, format!("ppc:{}", &m[2]), &group, &m[2], PPC_CATALOG, format!("pattern:{}", m[1].to_lowercase()));
    }

    for (name, value) in enum_values(repo, SHADER_HEADER, "ControlFlowOpcode")? {
        let id = format!("shader:control:{name}");
        push(Area::Shader, id, "Control flow", &name, SHADER_HEADER, format!("control:{value}"));
    }
    let lower = repo.read(SHADER_TRANSLATION)?;
    let last_vector = hex(&capture(r"alu\.vector_opcode\s*>\s*(\d+)", &lower, "the vector ALU limit")?[1])?;
    let scalar =
        capture(r"alu\.scalar_opcode\s*==\s*(\d+)\s*\|\|\s*alu\.scalar_opcode\s*>\s*(\d+)", &lower, "the scalar ALU limit")?;
    let (reserved, last_scalar) = (hex(&scalar[1])?, hex(&scalar[2])?);
    for n in 0..=last_vector {
        push(Area::Shader, format!("shader:vector:{n}"), "Vector ALU", &format!("V{n}"), SHADER_TRANSLATION, format!("vector:{n}"));
    }
    for n in (0..=last_scalar).filter(|n| *n != reserved) {
        push(Area::Shader, format!("shader:scalar:{n}"), "Scalar ALU", &format!("S{n}"), SHADER_TRANSLATION, format!("scalar:{n}"));
    }
    for m in re(r"case\s+(\d+)\s*:").captures_iter(fetch_switch(&lower)?) {
        let n = &m[1];
        push(Area::Shader, format!("shader:texture:{n}"), "Texture fetch", &format!("T{n}"), SHADER_TRANSLATION, format!("texture:{n}"));
    }
    capture(
        r"if \(opcode == 0\)\s*\{\s*result\.kind = ShaderInstructionKind::VertexFetch",
        &repo.read(SHADER_DECODER)?,
        "the vertex fetch decoder",
    )?;
    push(Area::Shader, "shader:vertex:0".into(), "Vertex fetch", "VFetch 0", SHADER_DECODER, "vertex:0".into());

    for (name, value) in enum_values(repo, GPU_TYPES, "PacketType")? {
        push(Area::Pm4, format!("pm4:header:{name}"), "Packet headers", &name, GPU_TYPES, format!("header:{value}"));
    }
    let groups = pm4_groups(&repo.read(COMMAND_PROCESSOR)?)?;
    for (name, value) in enum_values(repo, GPU_TYPES, "Type3Opcode")? {
        let group = groups.get(&name).copied().unwrap_or("Other");
        push(Area::Pm4, format!("pm4:type3:{name}"), group, &name, GPU_TYPES, format!("type3:0x{value:02X}"));
    }

    let kernel = kernel_registrations(repo)?;
    let kernel_reference = load_reference(repo, KERNEL_REFERENCE)?;
    check_against_reference(&kernel, &kernel_reference)?;
    let xam = xam_registrations(repo)?;
    let xam_reference = load_reference(repo, XAM_REFERENCE)?;
    check_against_reference(&xam, &xam_reference)?;
    let mut all = exports(&kernel, &kernel_reference, Area::Kernel);
    all.extend(exports(&xam, &xam_reference, Area::Xam));
    all.append(&mut items);

    let mut seen = BTreeSet::new();
    match all.iter().find(|item| !seen.insert(item.id.as_str())) {
        Some(twice) => Err(format!("{} is listed twice", twice.id)),
        None => Ok(all),
    }
}

/// Which kind of work each PM4 command does, from where the command processor
/// handles it.
pub fn pm4_groups(processor: &str) -> Result<BTreeMap<String, &'static str>> {
    let mut groups = BTreeMap::new();
    let draw = re(r"(?s)bool is_draw_opcode\(.*?\)\s*noexcept\s*\{(.*?)\n\}")
        .captures(processor)
        .ok_or("the GPU draw command list is missing")?;
    for m in re(r"case Type3Opcode::(\w+):").captures_iter(&draw[1]) {
        groups.insert(m[1].to_string(), "Drawing");
    }
    let packets = [
        ("ShaderPacket", "Shaders"),
        ("ShaderLoad", "Shaders"),
        ("SynchronizationPacket", "Synchronisation"),
        ("EventPacket", "Events"),
        ("StatePacket", "State"),
    ];
    for (packet, group) in packets {
        for emit in re(&format!(r"ir::{packet}\b")).find_iter(processor) {
            let mut start = emit.start().saturating_sub(420);
            while !processor.is_char_boundary(start) {
                start += 1;
            }
            for m in re(r"Type3Opcode::(\w+)").captures_iter(&processor[start..emit.start()]) {
                groups.entry(m[1].to_string()).or_insert(group);
            }
        }
    }
    // These share a branch but record different work.
    let fixed = [
        ("SetShaderConstants", "Shaders"),
        ("SetConstant", "State"),
        ("SetConstant2", "State"),
        ("ImLoad", "Shaders"),
        ("ImLoadImmediate", "Shaders"),
    ];
    for (name, group) in fixed {
        if re(&format!(r"Type3Opcode::{name}\b")).is_match(processor) {
            groups.insert(name.into(), group);
        }
    }
    for needed in ["Shaders", "Synchronisation", "Events", "State"] {
        if !groups.values().any(|group| *group == needed) {
            return Err(format!("no GPU command is handled as {needed}; the command processor scan is out of date"));
        }
    }
    Ok(groups)
}
