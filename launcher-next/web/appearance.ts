import catalogue from "../contracts/appearance.json";
import horizon from "../contracts/horizon.json";
import type { Snapshot } from "../contracts/launcher";
import { contrast, ensureContrast, mix, rgb } from "./colour";

/** Converted legacy palettes and artwork; `scripts/convert-appearance.mjs` owns them. */
export const { accents, backgrounds, palettes } = catalogue;
/** Nimauria Horizon themes, authored here and never touched by the converters. */
export const signaturePalettes = horizon.palettes;
export const allPalettes = [...signaturePalettes, ...palettes];
export const themes = [
  ...catalogue.themes.filter((theme) => theme.id === "system"),
  ...horizon.themes,
  ...catalogue.themes.filter((theme) => theme.id !== "system"),
];
/** Backgrounds drawn by the launcher itself rather than from theme raster art. */
export const vectorBackgrounds = horizon.backgrounds;
export type ThemeId = keyof typeof backgrounds | keyof typeof vectorBackgrounds;
export type Palette = (typeof allPalettes)[number];
export function backgroundChoices(id: ThemeId): string[] {
  return { ...backgrounds, ...vectorBackgrounds }[id];
}
export function isVectorTheme(id: string) {
  return Object.hasOwn(vectorBackgrounds, id);
}
export function rasterImage(id: string, variant: string) {
  return id === "light" || isVectorTheme(id)
    ? ""
    : `/theme-art/backgrounds/theme-${id}-${variant}.png`;
}
/** The ink that reads best on a filled accent. */
function inkFor(accent: string) {
  return ["#FFFFFF", "#061014", "#000000"].reduce((best, ink) =>
    contrast(ink, accent) > contrast(best, accent) ? ink : best,
  );
}
/** Converted palettes keep the original `#AARRGGBB` overlay notation. */
function overlayColour(value: string) {
  return value.length === 9 ? `#${value.slice(3)}${value.slice(1, 3)}` : value;
}
const corners = {
  rounded: { chip: "5px", control: "8px", panel: "12px", dialog: "14px" },
  soft: { chip: "4px", control: "5px", panel: "8px", dialog: "10px" },
  square: { chip: "2px", control: "4px", panel: "4px", dialog: "6px" },
};
export function resolveAppearance(
  state: Snapshot,
  systemDark: boolean,
  forcedContrast = false,
) {
  const settings = state.recovery?.safeMode
    ? {
        "ui/theme": "xenon-dark",
        "ui/accent": "default",
        "appearance/themeBackdrop": false,
        "appearance/decorLevel": "Minimal",
        "appearance/panelOpacity": 1,
        "accessibility/reduceMotion": true,
      }
    : (state.settings ?? {});
  const selected = String(
    settings["ui/theme"] ??
      (state.preferences.theme === "light" ? "light" : "system"),
  );
  const systemId = systemDark ? horizon.system.dark : horizon.system.light;
  const palette =
    allPalettes.find(
      (p) => p.id === (selected === "system" ? systemId : selected),
    ) ?? allPalettes.find((p) => p.id === systemId)!;
  const id = palette.id as ThemeId;
  const accentId = String(settings["ui/accent"] ?? "default");
  const custom = String(settings["ui/customAccent"] ?? "#35D7EA");
  const requested =
    accentId === "custom"
      ? custom
      : accents.find((a) => a.id === accentId)?.color;
  const override =
    requested && /^#[0-9a-f]{6}$/i.test(requested) ? requested : "";
  const accent = override || palette.accent;
  const highContrast =
    forcedContrast || Boolean(settings["accessibility/highContrast"]);
  const corner = String(settings["ui/corners"] ?? "rounded");
  const radius = corners[corner as keyof typeof corners] ?? corners.rounded;
  const variant = String(
    settings[`appearance/backdropVariant/${palette.id}`] ??
      palette.defaultBackdrop,
  );
  const activeVariant = backgroundChoices(id).includes(variant)
    ? variant
    : palette.defaultBackdrop;
  const enabled =
    settings["appearance/themeBackdrop"] !== false && !highContrast;
  const reduceMotion = Boolean(
    state.preferences.reducedMotion || settings["accessibility/reduceMotion"],
  );
  const decorLevel = String(settings["appearance/decorLevel"] ?? "Balanced");
  const panelOpacity = highContrast
    ? 1
    : Math.max(
        0,
        Math.min(1, Number(settings["appearance/panelOpacity"] ?? 0.94)),
      );

  // Nimauria Horizon roles. Every theme keeps its own palette; the roles it
  // lacks are derived here and held to WCAG contrast on all of its surfaces.
  const dark = palette.dark;
  const { text } = palette;
  const surfaces = [
    palette.window,
    palette.sidebar,
    palette.header,
    palette.surface,
    palette.surfaceAlt,
    palette.surfaceHover,
    palette.surfaceRaised,
    palette.input,
  ];
  const readable = (colour: string, extra: string[] = []) =>
    ensureContrast(
      colour,
      [...surfaces, ...extra],
      highContrast ? 7 : 4.5,
      text,
    );
  const accentStrong = override
    ? mix(accent, dark ? "#FFFFFF" : "#000000", 0.76)
    : palette.accentStrong;
  const accentSoft = override
    ? mix(accent, palette.surface, dark ? 0.2 : 0.12)
    : palette.accentSoft;
  const muted = highContrast ? text : readable(palette.textMuted);
  const faint = highContrast
    ? text
    : readable(mix(palette.textMuted, palette.window, 0.84));
  const line = highContrast ? (dark ? "#E8EEF1" : "#1A2630") : palette.border;
  const roles = horizon.roles[id];
  const secondary = readable(roles.secondary);
  const gold = readable(roles.gold);
  const success = readable(palette.success);
  const warning = readable(palette.warning);
  const danger = readable(palette.danger);
  const starlight = dark
    ? mix(accent, "#FFFFFF", 0.55)
    : mix(accent, text, 0.65);

  return {
    selected,
    id,
    palette,
    accent,
    accentId,
    corner,
    highContrast,
    reduceMotion,
    variant: activeVariant,
    enabled,
    intensity: Math.max(
      0.2,
      Math.min(1, Number(settings["appearance/backdropIntensity"] ?? 0.72)),
    ),
    decorLevel,
    /** Ornament density: structural threads only at minimal, none in high contrast. */
    decor: highContrast ? "off" : decorLevel.toLowerCase(),
    /** Travelling light on structural threads. */
    filigree: highContrast
      ? "off"
      : reduceMotion || decorLevel === "Minimal"
        ? "static"
        : "animated",
    transparency: panelOpacity >= 1 ? "reduced" : "full",
    image: rasterImage(palette.id, activeVariant),
    variables: {
      "--bg": palette.window,
      "--bg-sunken": dark
        ? mix(palette.window, "#000000", 0.76)
        : mix(palette.window, palette.border, 0.55),
      "--header": palette.header,
      "--sidebar": palette.sidebar,
      "--panel": palette.surface,
      "--surface": palette.surface,
      "--surface-alt": palette.surfaceAlt,
      "--surface-hover": palette.surfaceHover,
      "--surface-raised": palette.surfaceRaised,
      "--input": palette.input,
      "--line": line,
      "--border": line,
      "--border-strong": highContrast ? line : mix(palette.border, text, 0.84),
      "--border-control": highContrast
        ? line
        : ensureContrast(
            mix(palette.border, palette.textMuted, 0.5),
            [palette.window, palette.surface, palette.input],
            3,
            text,
          ),
      "--divider": highContrast ? line : palette.divider,
      "--text": text,
      "--muted": muted,
      "--text-faint": faint,
      "--accent": accent,
      /** The accent where it is used as text or a thin glyph. */
      "--accent-fg": readable(accent, [accentSoft]),
      "--accent-strong": accentStrong,
      "--accent-soft": accentSoft,
      "--accent-line": `${accent}59`,
      "--accent-text": override ? inkFor(accent) : palette.accentText,
      "--illumination": accentStrong,
      "--starlight": starlight,
      "--ornament": mix(accent, palette.textMuted, 0.6),
      "--teal": secondary,
      "--teal-soft": `${secondary}1A`,
      "--teal-line": `${secondary}59`,
      "--gold": gold,
      "--gold-soft": `${gold}1A`,
      "--gold-line": `${gold}59`,
      "--success": success,
      "--success-soft": `${success}1A`,
      "--success-line": `${success}59`,
      "--warning": warning,
      "--warning-soft": `${warning}1A`,
      "--warning-line": `${warning}59`,
      "--danger": danger,
      "--danger-soft": `${danger}1A`,
      "--danger-line": `${danger}66`,
      "--focus": highContrast
        ? secondary
        : ensureContrast(roles.secondary, surfaces, 3, text),
      "--selection": `${accent}55`,
      "--overlay": overlayColour(palette.overlay),
      "--surface-rgb": rgb(palette.surface).join(" "),
      "--header-rgb": rgb(palette.header).join(" "),
      "--panel-opacity": String(panelOpacity),
      "--chip-radius": radius.chip,
      "--control-radius": radius.control,
      "--panel-radius": radius.panel,
      "--dialog-radius": radius.dialog,
      "--focus-width": highContrast
        ? "3px"
        : settings["accessibility/enhancedFocus"]
          ? "4px"
          : "2px",
    },
  };
}
export type Appearance = ReturnType<typeof resolveAppearance>;
export function applyAppearance(appearance: Appearance) {
  const root = document.documentElement;
  root.dataset.theme = appearance.palette.dark ? "dark" : "light";
  root.dataset.themeId = appearance.id;
  root.dataset.motion = appearance.reduceMotion ? "reduced" : "normal";
  root.dataset.contrast = appearance.highContrast ? "high" : "normal";
  root.dataset.decor = appearance.decor;
  root.dataset.filigree = appearance.filigree;
  root.dataset.transparency = appearance.transparency;
  for (const [key, value] of Object.entries(appearance.variables))
    root.style.setProperty(key, value);
  root.style.colorScheme = appearance.palette.dark ? "dark" : "light";
}
