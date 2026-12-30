import { describe, expect, it } from "vitest";
import { renderToStaticMarkup } from "react-dom/server";
import type { Game, Snapshot } from "../contracts/launcher";
import catalogue from "../contracts/localization.json";
import { initialState } from "./backend";
import { continueCandidate, greetingKey, statusRows } from "./dashboard";
import { jobTone, sessionTone } from "./status";
import { Context, type LauncherContext } from "./ui/context";
import { Activity } from "./ui/Dashboard";

const game = (id: string, lastPlayed: string | null): Game => ({
  id,
  title: `Title ${id}`,
  module: "Fixture module",
  description: "",
  favorite: false,
  lastPlayed,
  addedAt: "1000",
});
export function render(
  state: Snapshot,
  element: React.ReactNode,
  overrides: Partial<LauncherContext> = {},
) {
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
    ...overrides,
  };
  return renderToStaticMarkup(
    <Context.Provider value={context}>{element}</Context.Provider>,
  );
}

describe("dashboard", () => {
  it("greets by the local hour", () => {
    expect([2, 8, 13, 21].map(greetingKey)).toEqual([
      "home.greeting.night",
      "home.greeting.morning",
      "home.greeting.afternoon",
      "home.greeting.evening",
    ]);
  });
  it("offers to continue only a really played game, newest first", () => {
    expect(continueCandidate([game("new", null)])).toBeUndefined();
    const fixtureOnly: Game = {
      ...game("fixture", null),
      fixtureActivity: { playCount: 1, totalPlayTimeMs: 5, lastPlayed: "9000" },
    };
    expect(continueCandidate([fixtureOnly])).toBeUndefined();
    expect(
      continueCandidate([
        game("older", "2000"),
        game("never", null),
        game("newer", "2026-11-01T10:00:00Z"),
      ])?.id,
    ).toBe("newer");
  });
  it("reports launcher status from the snapshot, with translated labels", () => {
    const state = initialState();
    expect(statusRows(state).map((row) => [row.id, row.tone])).toEqual([
      ["runtime", "neutral"],
      ["services", "info"],
      ["operations", "neutral"],
      ["notifications", "neutral"],
    ]);
    state.mode = "native";
    state.capabilities.runtime = true;
    state.jobs = [{ id: "j", title: "Job", state: "running", progress: 10 }];
    state.notifications = [
      { id: "n", title: "n", message: "n", read: false, time: "1" },
    ];
    state.recovery = { safeMode: true } as Snapshot["recovery"];
    const rows = statusRows(state);
    expect(rows.map((row) => row.tone)).toEqual([
      "ok",
      "ok",
      "progress",
      "info",
      "warning",
    ]);
    expect(rows[2].count).toBe(1);
    for (const row of [...statusRows(initialState()), ...rows])
      for (const key of [row.label, row.value])
        for (const id of ["en", "fr", "de", "es"] as const)
          expect(
            (catalogue.translations[id] as Record<string, string>)[key],
            `${id}:${key}`,
          ).toBeTruthy();
  });
  it("maps wire states to distinct status tones", () => {
    expect(
      [
        "completed",
        "failed",
        "queued",
        "running",
        "cancelled",
        "interrupted",
      ].map(jobTone),
    ).toEqual(["ok", "danger", "paused", "progress", "neutral", "warning"]);
    expect(
      ["running", "failed", "crashed", "stopped", "launching"].map(sessionTone),
    ).toEqual(["ok", "danger", "danger", "neutral", "progress"]);
  });
  it("renders an empty library without inventing activity", () => {
    const html = render(initialState(), <Activity />);
    expect(html).toContain("Launcher status");
    expect(html).toContain("No sessions yet");
    expect(html).not.toContain("Continue playing");
    expect(html).not.toContain("Recently added");
  });
  it("features the last played game and keeps Play behind the runtime policy", () => {
    const state = initialState();
    state.games = [game("a", "5000"), game("b", null)];
    state.history = [
      {
        id: "h",
        gameId: "a",
        title: "Title a",
        state: "failed",
        time: "5000",
        durationMs: 1000,
      },
    ] as Snapshot["history"];
    const html = render(state, <Activity />);
    expect(html).toContain('aria-label="Continue playing"');
    expect(html).toContain('aria-label="Recently added"');
    expect(html).toContain('aria-label="Recently played"');
    expect(html).toMatch(/<button class="primary" disabled="">Play<\/button>/);
    expect(html).toContain("Play is not available right now");
    // Failed sessions carry a glyph and a text label, not colour alone.
    expect(html).toMatch(
      /signal-glyph tone-danger[\s\S]*?<span>failed<\/span>/,
    );
    state.capabilities.runtime = true;
    expect(render(state, <Activity />)).toContain(
      '<button class="primary">Play</button>',
    );
    const filtered = render(state, <Activity />, { query: "Title b" });
    expect(filtered).not.toContain("Continue playing");
  });
});
