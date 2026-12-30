import { describe, expect, it } from "vitest";
import { existsSync, readFileSync } from "node:fs";
import { renderToStaticMarkup } from "react-dom/server";
import builtin from "../contracts/localization.json";
import type { Job, Snapshot } from "../contracts/launcher";
import { initialState } from "./backend";
import { Context, type LauncherContext } from "./ui/context";
import {
  DeveloperTools,
  developerTools,
  packageForm,
  toolValues,
  toolWrites,
} from "./ui/DeveloperTools";
import { NetworkPlay, peerList } from "./ui/NetworkPlay";
import { ModuleRepositories } from "./ui/ModuleRepositories";
import { PreparationPanel, preparationJobs } from "./ui/Preparation";

const source = (path: string) =>
  readFileSync(new URL(`../../${path}`, import.meta.url), "utf8");
const unique = (values: Iterable<string>) => [...new Set(values)].sort();
const matches = (text: string, pattern: RegExp) =>
  unique([...text.matchAll(pattern)].map((match) => match[1]));
const contractFlags = (id: string) =>
  unique(
    developerTools
      .find((tool) => tool.id === id)!
      .arguments.flatMap((argument) => (argument.flag ? [argument.flag] : [])),
  );
const comparisons = /==\s*"(--[a-z0-9-]+)"/g;

/** recomp_tools.cpp is shared: a `tool == "x" &&` flag belongs to x alone. */
function recompFlags(tool: string) {
  const own = new Map<string, string>();
  const all: string[] = [];
  for (const line of source("tools/recomp_tools.cpp").split("\n")) {
    const owner = line.match(/tool == "([a-z-]+)" &&/)?.[1];
    for (const flag of matches(line, comparisons)) {
      if (owner) own.set(flag, owner);
      all.push(flag);
    }
  }
  return unique(all).filter(
    (flag) => flag !== "--help" && (!own.has(flag) || own.get(flag) === tool),
  );
}

describe("developer tool contract matches the tools' option parsers", () => {
  it("covers every tool the launcher promises", () => {
    expect(developerTools.map((tool) => tool.id).sort()).toEqual(
      [
        "draw-bench",
        "gpu-replay",
        "hint-port",
        "import-scanner",
        "ir-dump",
        "module-inspector",
        "ppc-disasm",
        "recomp-driver",
        "run_capture",
        "run_summary",
        "shader-bench",
        "xenon-extract",
        "xenon-package",
        "xenon-prepare",
        "xenon_runtime_host",
      ].sort(),
    );
    // Every executable the tools build tree adds must have a form.
    const cmake = source("tools/CMakeLists.txt");
    const names = matches(cmake, /add_executable\(\s*([a-z][a-z-]+)/g);
    for (const name of names)
      if (name !== "xenon-player")
        expect(
          developerTools.some((tool) => tool.executable === name),
          name,
        ).toBe(true);
  });
  it.each(["recomp-driver", "ppc-disasm", "ir-dump"])("%s", (tool) => {
    expect(contractFlags(tool)).toEqual(recompFlags(tool));
  });
  it.each(["module-inspector", "import-scanner"])("%s", (tool) => {
    expect(contractFlags(tool)).toEqual(recompFlags(tool));
  });
  it.each([
    ["xenon-prepare", "tools/xenon_prepare/options.cpp"],
    ["hint-port", "tools/hint_port.cpp"],
    ["shader-bench", "tools/shader_bench.cpp"],
    ["draw-bench", "tools/draw_bench.cpp"],
    ["gpu-replay", "tools/gpu_replay.cpp"],
    ["xenon-extract", "tools/xenon_extract/main.cpp"],
  ])("%s", (tool, path) => {
    expect(contractFlags(tool)).toEqual(
      matches(source(path), comparisons).filter((flag) => flag !== "--help"),
    );
  });
  it("xenon-package", () => {
    const path = "tools/xenon_package/main.cpp";
    expect(existsSync(new URL(`../../${path}`, import.meta.url))).toBe(true);
    expect(contractFlags("xenon-package")).toEqual(
      matches(source(path), /\{"(--[a-z0-9-]+)",\s*(?:true|false)\}/g).filter(
        (flag) => flag !== "--help",
      ),
    );
  });
  it("runtime host", () => {
    expect(contractFlags("xenon_runtime_host")).toEqual(
      matches(
        source("runtime_host/src/host_setup.cpp"),
        /kFlag = "(--[a-z-]+)"/g,
      ),
    );
  });
  it("Python tools", () => {
    const capture = source("tools/development/run_capture.py");
    const keys = capture.match(
      /for key in \(([^)]*)\):\s*\n\s*parser\.add/,
    )![1];
    expect(contractFlags("run_capture")).toEqual(
      unique([
        ...matches(capture, /add_argument\("(--[a-z-]+)"/g),
        ...matches(keys, /"([a-z_]+)"/g).map(
          (key) => `--${key.replaceAll("_", "-")}`,
        ),
      ]),
    );
    expect(contractFlags("run_summary")).toEqual(
      matches(source("tools/run_summary.py"), /add_argument\("(--[a-z-]+)"/g),
    );
  });
  it("matches the positional order of the tools that have one", () => {
    const positional = (id: string) =>
      developerTools
        .find((tool) => tool.id === id)!
        .arguments.filter((argument) => argument.kind === "positional")
        .map((argument) => argument.id);
    expect(positional("hint-port")).toEqual([
      "source",
      "target",
      "source-hints",
      "out-hints",
    ]);
    expect(positional("xenon-extract")).toEqual(["image", "destination"]);
    expect(positional("recomp-driver")).toEqual(["input", "output"]);
  });
  it("describes every argument with a translated message", () => {
    for (const tool of developerTools)
      for (const key of [
        tool.description,
        ...tool.arguments.map((argument) => argument.help),
      ])
        for (const language of ["en", "fr", "de", "es"] as const)
          expect(
            (builtin.translations[language] as Record<string, string>)[key],
            `${language}:${key}`,
          ).toBeTruthy();
  });
});

const prepareJob = (fields: Partial<Job>): Job => ({
  id: "job",
  title: "Prepare Fixture",
  kind: "game.prepare",
  state: "running",
  progress: 40,
  ...fields,
});
function render(element: React.ReactNode, state: Snapshot) {
  const context: LauncherContext = {
    state,
    busy: false,
    query: "",
    setQuery: () => {},
    navigate: () => {},
    openGame: () => {},
    libraryBrowse: {
      selected: "",
      filter: "All games",
      sort: "A–Z",
      scroll: 0,
    },
    setLibraryBrowse: () => {},
    action: async () => true,
    pick: async () => [],
    refresh: async () => {},
    clearNavigationIntent: () => {},
  };
  return renderToStaticMarkup(
    <Context.Provider value={context}>{element}</Context.Provider>,
  );
}
const native = (): Snapshot => ({ ...initialState(), mode: "native" });
const developerState = (): Snapshot => ({
  ...native(),
  settings: { "developer/modeEnabled": true },
  developer: {
    toolsDirectory: "",
    sourceCheckout: "",
    pythonPath: "",
    prepareToolPath: "",
    prepare: {
      available: false,
      path: "",
      source: "",
      problem: "xenon-prepare was not found",
    },
    tools: [{ id: "xenon-prepare", available: false, path: "" }],
  },
});

describe("developer area", () => {
  const tool = (id: string) => developerTools.find((row) => row.id === id)!;
  it("builds argument values without a shell string", () => {
    expect(
      toolValues(tool("xenon-prepare"), {
        content: 'C:/Jeux é/"a & b".iso',
        "cache-root": "",
        force: true,
        query: false,
      }),
    ).toEqual({ content: 'C:/Jeux é/"a & b".iso', force: true });
    expect(
      toolValues(tool("run_capture"), {
        env: "A=1\r\nB=two words\n",
        compare: "runA\nrunB",
      }),
    ).toEqual({ env: ["A=1", "B=two words"], compare: ["runA", "runB"] });
  });
  it("asks for confirmation whenever a run can write", () => {
    expect(toolWrites(tool("ir-dump"), { input: "a.xex" })).toBe(false);
    expect(toolWrites(tool("ir-dump"), { "knowledge-export": "k.json" })).toBe(
      true,
    );
    expect(toolWrites(tool("xenon_runtime_host"), {})).toBe(true);
  });
  it("fills the package form from an installed, prepared module", () => {
    const state = native();
    const module = {
      id: "m",
      name: "Module",
      version: "1.2.0",
      path: "C:/modules/m",
      enabled: true,
      schema: [],
      settings: {},
    };
    state.games = [
      {
        id: "g",
        title: "Game",
        module: "Module",
        moduleId: "m",
        description: "",
        favorite: false,
        lastPlayed: null,
        preparation: {
          nativeExtensionPath: "C:/cache/m.dll",
          moduleId: "m",
          moduleVersion: "1.2.0",
          outcome: "prepared",
          preparedAt: "1",
        },
      },
    ];
    expect(packageForm(state, module)).toEqual({
      module: "C:/modules/m",
      "native-extension": "C:/cache/m.dll",
      name: "Module",
      "package-version": "1.2.0",
      format: "zip",
    });
  });
  it("stays hidden until developer mode is enabled", () => {
    expect(render(<DeveloperTools />, native())).toBe("");
    const html = render(<DeveloperTools />, developerState());
    expect(html).toContain("No game files are included");
    expect(html).toContain("right to share it");
    expect(html).toContain("xenon-prepare was not found");
    for (const row of developerTools) expect(html).toContain(row.id);
  });
  it("shows output, exit code and the command line of a run", () => {
    const state = developerState();
    state.jobs = [
      {
        id: "r",
        title: "ir-dump",
        kind: "developer.tool",
        state: "failed",
        progress: 0,
        exitCode: 3,
        commandLine: "ir-dump input.xex",
        output: "analysis <failed>",
      },
    ];
    const html = render(<DeveloperTools />, state);
    expect(html).toContain("exit code 3");
    expect(html).toContain("ir-dump input.xex");
    expect(html).toContain("analysis &lt;failed&gt;");
    expect(html).toContain("Copy command line");
  });
});

describe("repositories, preparation and co-op", () => {
  const repository = {
    branch: "main",
    enabled: true,
    state: "ready",
    lastError: "",
    lastChecked: "",
    entries: 2,
  };
  it("lets only added repositories be removed", () => {
    const state = native();
    state.moduleRepositories = [
      { ...repository, repository: "nimauria/Xenon-Modules", official: true },
      {
        ...repository,
        repository: "someone/mods",
        official: false,
        state: "error",
        lastError: "Not found",
      },
    ];
    const html = render(<ModuleRepositories />, state);
    expect(html).toContain('aria-label="Remove someone/mods"');
    expect(html).not.toContain('aria-label="Remove nimauria/Xenon-Modules"');
    expect(html).toContain("runs with your permissions");
    expect(html).toContain("Not found");
  });
  it("shows the newest preparation of each game with progress and cancel", () => {
    const jobs = [
      prepareJob({ id: "old", gameId: "a", state: "failed" }),
      prepareJob({ id: "new", gameId: "a", canCancel: true }),
      prepareJob({ id: "done", gameId: "b", state: "completed" }),
    ];
    expect(preparationJobs(jobs).map((job) => job.id)).toEqual(["new"]);
    const html = render(<PreparationPanel />, { ...native(), jobs });
    expect(html).toContain('value="40"');
    expect(html).toContain("Cancel preparation");
  });
  it("never presents Xenon Network as available without a service", () => {
    expect(peerList(" 10.0.0.2,host.local\n\n 10.0.0.3 ")).toEqual([
      "10.0.0.2",
      "host.local",
      "10.0.0.3",
    ]);
    const offline = render(<NetworkPlay />, native());
    expect(offline).toContain("Xenon Network (not available)");
    expect(offline).not.toContain("firewall");
    const state = native();
    state.multiplayer = {
      mode: "systemLink",
      peers: [],
      adapterAddress: "",
      displayName: "",
    };
    state.settings = { "network/baseUrl": "https://example.invalid" };
    const link = render(<NetworkPlay />, state);
    expect(link).toContain("firewall");
    expect(link).not.toContain("(not available)");
  });
});
