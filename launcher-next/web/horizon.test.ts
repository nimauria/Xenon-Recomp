import { describe, expect, it } from "vitest";
import { existsSync, readFileSync, readdirSync, statSync } from "node:fs";
import { resolve } from "node:path";
import definitions from "../contracts/settings.json";
import {
  accents,
  allPalettes,
  backgroundChoices,
  resolveAppearance,
  themes,
  type ThemeId,
} from "./appearance";
import { initialState, PreviewTransport } from "./backend";
import { contrast, ensureContrast, mix } from "./colour";

const state = (settings: Record<string, unknown> = {}) => {
  const value = initialState();
  value.settings = settings;
  return value;
};
const setting = (key: string) => definitions.find((d) => d.key === key)!;

describe("Horizon signature themes", () => {
  it("is the default, following the system colour scheme", () => {
    for (const settings of [{}, { "ui/theme": "system" }]) {
      expect(resolveAppearance(state(settings), true).id).toBe("horizon");
      expect(resolveAppearance(state(settings), false).id).toBe("pearl");
    }
    expect(setting("ui/theme").default).toBe("system");
  });
  it("keeps the older light preference and recovers from unknown theme ids", () => {
    const legacy = initialState();
    legacy.preferences.theme = "light";
    expect(resolveAppearance(legacy, true).id).toBe("light");
    const unknown = state({ "ui/theme": "removed-theme" });
    expect(resolveAppearance(unknown, true).id).toBe("horizon");
    expect(resolveAppearance(unknown, false).id).toBe("pearl");
  });
  it("keeps safe mode on its known palette with decoration and motion off", () => {
    const safe = state({ "ui/theme": "pearl" });
    safe.recovery = {
      ...safe.recovery,
      safeMode: true,
    } as typeof safe.recovery;
    const appearance = resolveAppearance(safe, false);
    expect(appearance.id).toBe("xenon-dark");
    expect(appearance.enabled).toBe(false);
    expect(appearance.filigree).toBe("static");
    expect(appearance.transparency).toBe("reduced");
  });
  it("matches the saved-setting contract for every theme and background", () => {
    expect(setting("ui/theme").options.map((o) => o.value)).toEqual(
      themes.map((theme) => theme.id),
    );
    expect(themes.map((theme) => theme.id)).toEqual([
      "system",
      "horizon",
      "pearl",
      "xenon-dark",
      "carbon",
      "industrial",
      "light",
    ]);
    for (const palette of allPalettes) {
      const choice = setting(`appearance/backdropVariant/${palette.id}`);
      expect(choice.default).toBe(palette.defaultBackdrop);
      expect(choice.options.map((o) => o.value)).toEqual(
        backgroundChoices(palette.id as ThemeId),
      );
    }
  });
  it("saves the new themes through the preview transport and rejects others", async () => {
    const transport = new PreviewTransport(initialState(), () => {});
    for (const value of ["horizon", "pearl", "carbon", "system"])
      await transport.request("launcher.action", {
        action: "settings.set",
        data: { key: "ui/theme", value },
      });
    await transport.request("launcher.action", {
      action: "settings.set",
      data: { key: "appearance/backdropVariant/pearl", value: "aurora" },
    });
    await expect(
      transport.request("launcher.action", {
        action: "settings.set",
        data: { key: "ui/theme", value: "unknown" },
      }),
    ).rejects.toThrow();
    expect(
      resolveAppearance(
        await transport.request("application.snapshot", {}),
        false,
      ).variant,
    ).toBe("aurora");
  });
  it("draws vector backgrounds scoped to the Horizon themes", () => {
    const appearance = resolveAppearance(
      state({
        "ui/theme": "horizon",
        "appearance/backdropVariant/horizon": "constellation",
        "appearance/backdropVariant/carbon": "tech",
      }),
      true,
    );
    expect(appearance.variant).toBe("constellation");
    expect(appearance.image).toBe("");
    expect(
      resolveAppearance(
        state({
          "ui/theme": "horizon",
          "appearance/backdropVariant/horizon": "orbit",
        }),
        true,
      ).variant,
    ).toBe("filigree");
  });
  it("applies ornament, motion and transparency preferences", () => {
    const base = resolveAppearance(state(), true);
    expect([base.decor, base.filigree, base.transparency]).toEqual([
      "balanced",
      "animated",
      "full",
    ]);
    expect(
      resolveAppearance(state({ "appearance/decorLevel": "Minimal" }), true)
        .filigree,
    ).toBe("static");
    expect(
      resolveAppearance(state({ "accessibility/reduceMotion": true }), true)
        .filigree,
    ).toBe("static");
    expect(
      resolveAppearance(state({ "appearance/panelOpacity": 1 }), true)
        .transparency,
    ).toBe("reduced");
    const high = resolveAppearance(state(), true, true);
    expect([high.decor, high.filigree, high.transparency]).toEqual([
      "off",
      "off",
      "reduced",
    ]);
  });
  it("keeps control radii consistent with the corner preference", () => {
    for (const [corner, radius] of [
      ["rounded", "8px"],
      ["soft", "5px"],
      ["square", "4px"],
    ])
      expect(
        resolveAppearance(state({ "ui/corners": corner }), true).variables[
          "--control-radius"
        ],
      ).toBe(radius);
  });
  it("holds text, accents and focus to WCAG contrast in every theme", () => {
    const choices = [
      ...accents.map((accent) => ({ "ui/accent": accent.id })),
      ...["#000000", "#FFFFFF", "#777777", "#FF0000"].map((colour) => ({
        "ui/accent": "custom",
        "ui/customAccent": colour,
      })),
    ];
    for (const palette of allPalettes)
      for (const accent of choices)
        for (const highContrast of [false, true]) {
          const v = resolveAppearance(
            state({
              ...accent,
              "ui/theme": palette.id,
              "accessibility/highContrast": highContrast,
            }),
            palette.dark,
          ).variables;
          const label = `${palette.id} ${JSON.stringify(accent)} ${highContrast}`;
          const surfaces = [
            v["--bg"],
            v["--sidebar"],
            v["--surface"],
            v["--surface-alt"],
            v["--surface-hover"],
          ];
          for (const surface of surfaces) {
            for (const role of [
              "--text",
              "--muted",
              "--text-faint",
              "--accent-fg",
              "--teal",
              "--gold",
              "--success",
              "--warning",
              "--danger",
            ] as const)
              expect(
                contrast(v[role], surface),
                `${label} ${role} on ${surface}`,
              ).toBeGreaterThanOrEqual(4.5);
            expect(
              contrast(v["--focus"], surface),
              `${label} focus`,
            ).toBeGreaterThanOrEqual(3);
          }
          expect(
            contrast(v["--accent-text"], v["--accent"]),
            `${label} ink on accent`,
          ).toBeGreaterThanOrEqual(4.5);
          expect(
            contrast(v["--border-control"], v["--surface"]),
            `${label} control boundary`,
          ).toBeGreaterThanOrEqual(3);
        }
  });
  it("only moves a colour as far as contrast requires", () => {
    expect(ensureContrast("#B9A1FF", ["#0A0E19"], 4.5, "#EEF0F8")).toBe(
      "#B9A1FF",
    );
    const adjusted = ensureContrast("#18C8BA", ["#FFFFFF"], 4.5, "#142230");
    expect(adjusted).not.toBe("#142230");
    expect(contrast(adjusted, "#FFFFFF")).toBeGreaterThanOrEqual(4.5);
    expect(mix("#000000", "#ffffff", 0.5)).toBe("#808080");
  });
});

describe("offline interface assets", () => {
  const folder = resolve("web/styles");
  const sheets = [
    resolve("web/style.css"),
    ...readdirSync(folder).map((file) => resolve(folder, file)),
  ].map((file) => readFileSync(file, "utf8"));
  it("requests no remote stylesheet, font or image", () => {
    for (const sheet of [...sheets, readFileSync("index.html", "utf8")])
      expect(sheet).not.toMatch(
        /(?:url\(|@import\s+|(?:src|href)=)\s*["']?(?:https?:)?\/\//,
      );
  });
  it("bundles every referenced font as a file the content policy allows", () => {
    const files = [
      ...readFileSync(resolve(folder, "fonts.css"), "utf8").matchAll(
        /url\(([^)]+\.woff2)\)/g,
      ),
    ].map((match) => resolve(folder, match[1]));
    expect(files.length).toBeGreaterThanOrEqual(6);
    for (const file of files) {
      expect(existsSync(file), file).toBe(true);
      // Smaller files would be inlined as data: URLs, which font loading rejects.
      expect(statSync(file).size).toBeGreaterThan(4096);
    }
    expect(readFileSync("native/host/main.cpp", "utf8")).toContain(
      '"font/woff2"',
    );
  });
  it("ships the licence of each bundled font", () => {
    const collector = readFileSync("scripts/collect-licenses.mjs", "utf8");
    for (const name of ["manrope", "cormorant-garamond", "jetbrains-mono"]) {
      expect(collector).toContain(`@fontsource-variable/${name}`);
      expect(
        readFileSync(
          `node_modules/@fontsource-variable/${name}/LICENSE`,
          "utf8",
        ),
      ).toContain("SIL Open Font License");
    }
  });
});
