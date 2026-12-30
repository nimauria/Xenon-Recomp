import { describe, expect, it, vi } from "vitest";
import { readFileSync, readdirSync, statSync } from "node:fs";
import { join } from "node:path";
import { renderToStaticMarkup } from "react-dom/server";
import { initialState } from "./backend";
import { koFiUrl, openKoFi, supportSection } from "./links";
import { commandResults } from "./search";
import { Context, type LauncherContext } from "./ui/context";
import { Support } from "./ui/pages";
import { SupportCreator } from "./ui/SupportCreator";

function render(
  element: React.ReactNode,
  overrides: Partial<LauncherContext> = {},
) {
  const context: LauncherContext = {
    state: initialState(),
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
const native = () => ({ ...initialState(), mode: "native" as const });
function sources(folder: string): string[] {
  return readdirSync(folder).flatMap((name) => {
    const path = join(folder, name);
    if (statSync(path).isDirectory())
      return name === "generated" ? [] : sources(path);
    return /\.(tsx?|css|js|html)$/.test(name) && !name.includes(".test.")
      ? [path]
      : [];
  });
}

describe("support the creator", () => {
  it("hands the exact Ko-fi address to the external-link action", async () => {
    const action = vi.fn().mockResolvedValue(true);
    await openKoFi(action);
    expect(action).toHaveBeenCalledExactlyOnceWith("system.openUrl", {
      url: "https://ko-fi.com/nimauria",
    });
    expect(koFiUrl).toBe("https://ko-fi.com/nimauria");
  });
  it("keeps native external links restricted to HTTPS", () => {
    const service = readFileSync(
      "native/application/launcher_service.cpp",
      "utf8",
    );
    expect(service).toContain('url.rfind("https://", 0) != 0');
    expect(koFiUrl.startsWith("https://")).toBe(true);
  });
  it("is a section of Support, reachable by deep link and command search", () => {
    expect(supportSection()).toBe("help");
    expect(supportSection("donate")).toBe("donate");
    expect(supportSection("elsewhere")).toBe("help");
    const overview = render(<Support />);
    expect(overview).toContain('data-support-section="donate"');
    expect(overview).toContain("Support me on Ko-fi");
    expect(overview).not.toContain(koFiUrl);
    const donate = render(<Support />, {
      navigationIntent: { page: "Support", section: "donate" },
    });
    expect(donate).toContain("Xenon is free for everyone.");
    expect(donate).toContain(koFiUrl);
    for (const query of ["donate", "kofi", "ko-fi"])
      expect(commandResults(initialState(), query)[0]).toMatchObject({
        id: "support:donate",
        intent: { type: "navigate", page: "Support", section: "donate" },
      });
  });
  it("opens only from the desktop launcher and embeds nothing remote", () => {
    const preview = render(<SupportCreator />);
    expect(preview).toMatch(
      /<button class="primary" disabled="">Open Ko-fi in your browser/,
    );
    expect(preview).toContain("Copy Ko-fi address");
    const desktop = render(<SupportCreator />, { state: native() });
    expect(desktop).toContain(
      '<button class="primary">Open Ko-fi in your browser',
    );
    for (const html of [preview, desktop]) {
      expect(html).not.toMatch(/<(img|iframe|script|object|embed|link)\b/);
      expect(html).not.toMatch(/\b(src|href)=/);
    }
  });
  it("mentions the Ko-fi address in one place and keeps the content policy closed", () => {
    const mentions = [
      ...sources("web"),
      ...sources("public").filter((path) => !path.includes("licenses")),
      "index.html",
    ].filter((path) =>
      /https:\/\/ko-fi\.com/i.test(readFileSync(path, "utf8")),
    );
    expect(mentions.map((path) => path.replaceAll("\\", "/"))).toEqual([
      "web/links.ts",
    ]);
    for (const file of ["index.html", "native/host/main.cpp"])
      expect(readFileSync(file, "utf8")).not.toMatch(/ko-?fi/i);
  });
});
