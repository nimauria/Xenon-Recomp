import { t, tText } from "../localization";
import { useEffect, useState } from "react";
import {
  themes,
  accents,
  backgroundChoices,
  isVectorTheme,
  rasterImage,
  resolveAppearance,
  type Appearance,
} from "../appearance";
import { HorizonScene } from "./HorizonScene";
import { useLauncher } from "./context";
function ThemeSwatch({ themes }: { themes: Appearance[] }) {
  return (
    <span className="theme-swatch">
      {themes.map(({ palette, accent }) => (
        <span
          key={palette.id}
          style={{ background: palette.window, borderColor: palette.border }}
        >
          <i style={{ background: palette.sidebar }} />
          <b style={{ background: palette.surface, color: palette.text }}>
            Aa
            <i style={{ background: accent }} />
          </b>
        </span>
      ))}
    </span>
  );
}
const variantLabels: Record<string, string> = {
  hud: "ui.c40c747ee79e",
  filigree: "appearance.variant.filigree",
  constellation: "appearance.variant.constellation",
  aurora: "appearance.variant.aurora",
};
function RangeSetting({
  label,
  value,
  min,
  disabled,
  commit,
}: {
  label: string;
  value: number;
  min: number;
  disabled: boolean;
  commit: (value: number) => void;
}) {
  const [draft, setDraft] = useState(value);
  useEffect(() => setDraft(value), [value]);
  const save = (next: number) => {
    if (next !== value) commit(next);
  };
  return (
    <label>
      {label}
      <output>{Math.round(draft * 100)}%</output>
      <input
        type="range"
        aria-label={label}
        min={min}
        max="1"
        step=".02"
        value={draft}
        disabled={disabled}
        onChange={(event) => setDraft(Number(event.target.value))}
        onPointerUp={(event) => save(Number(event.currentTarget.value))}
        onKeyUp={(event) => save(Number(event.currentTarget.value))}
        onBlur={(event) => save(Number(event.currentTarget.value))}
      />
    </label>
  );
}
export function AppearanceSettings() {
  const { state, busy, action } = useLauncher();
  const [dark, setDark] = useState(
    matchMedia("(prefers-color-scheme: dark)").matches,
  );
  useEffect(() => {
    const media = matchMedia("(prefers-color-scheme: dark)");
    const update = () => setDark(media.matches);
    media.addEventListener("change", update);
    return () => media.removeEventListener("change", update);
  }, []);
  const appearance = resolveAppearance(state, dark);
  const settings = state.settings ?? {};
  const save = (key: string, value: unknown) =>
    void action("settings.set", { key, value });
  return (
    <div className="appearance-settings">
      <h3>{t("ui.efb52e7172b7")}</h3>
      <div className="theme-options">
        {themes.map((theme) => {
          const preview = (systemDark: boolean) =>
            resolveAppearance(
              { ...state, settings: { ...settings, "ui/theme": theme.id } },
              systemDark,
            );
          return (
            <button
              key={theme.id}
              disabled={busy}
              aria-pressed={appearance.selected === theme.id}
              onClick={() => save("ui/theme", theme.id)}
            >
              <ThemeSwatch
                themes={
                  theme.id === "system"
                    ? [preview(true), preview(false)]
                    : [preview(dark)]
                }
              />
              {tText(theme.label)}
            </button>
          );
        })}
      </div>
      {appearance.selected === "system" && (
        <p className="appearance-note">{t("appearance.system")}</p>
      )}
      <h3>{t("ui.12376f4cbd6c")}</h3>
      <div className="accent-options">
        {accents.map((accent) => (
          <button
            key={accent.id}
            disabled={busy}
            aria-pressed={appearance.accentId === accent.id}
            onClick={() => save("ui/accent", accent.id)}
          >
            <i
              style={{
                background:
                  accent.color ||
                  (accent.id === "custom"
                    ? String(settings["ui/customAccent"] ?? "#35D7EA")
                    : appearance.palette.accent),
              }}
            />
            {tText(accent.label)}
          </button>
        ))}
      </div>
      {appearance.accentId === "custom" && (
        <label>
          {t("ui.e1535e71560f")}
          <input
            type="color"
            aria-label={t("ui.a37c3fad1a72")}
            disabled={busy}
            value={String(settings["ui/customAccent"] ?? "#35D7EA")}
            onChange={(e) => save("ui/customAccent", e.target.value)}
          />
        </label>
      )}
      <label>
        {t("ui.4ce0a25a3684")}
        <select
          value={appearance.corner}
          disabled={busy}
          onChange={(e) => save("ui/corners", e.target.value)}
        >
          <option value="rounded">{t("ui.0a62cd800f27")}</option>
          <option value="soft">{t("ui.5964d4672956")}</option>
          <option value="square">{t("ui.c11092bc0861")}</option>
        </select>
      </label>
      <h3>{t("ui.ea2b8a878841")}</h3>
      <label>
        {t("ui.0e858e7d52a3")}
        <input
          type="checkbox"
          checked={settings["appearance/themeBackdrop"] !== false}
          disabled={busy}
          onChange={(e) => save("appearance/themeBackdrop", e.target.checked)}
        />
      </label>
      <div className="background-options">
        {backgroundChoices(appearance.id).map((variant) => (
          <button
            key={variant}
            disabled={busy}
            aria-pressed={appearance.variant === variant}
            onClick={() =>
              save(`appearance/backdropVariant/${appearance.id}`, variant)
            }
          >
            {isVectorTheme(appearance.id) ? (
              <HorizonScene className="background-preview" variant={variant} />
            ) : rasterImage(appearance.id, variant) ? (
              <img
                loading="lazy"
                src={rasterImage(appearance.id, variant)}
                alt=""
              />
            ) : (
              <span className="background-minimal">{t("ui.057b5de48d7b")}</span>
            )}
            <span>
              {variantLabels[variant]
                ? t(variantLabels[variant])
                : variant[0].toUpperCase() + variant.slice(1)}
            </span>
          </button>
        ))}
      </div>
      <RangeSetting
        label={t("ui.5e7d9ba19671")}
        value={appearance.intensity}
        min={0.2}
        disabled={busy}
        commit={(value) => save("appearance/backdropIntensity", value)}
      />
      <label>
        {t("ui.5a02b0538c33")}
        <select
          value={appearance.decorLevel}
          disabled={busy}
          onChange={(e) => save("appearance/decorLevel", e.target.value)}
        >
          {["Minimal", "Balanced", "Full"].map((level) => (
            <option key={level}>{level}</option>
          ))}
        </select>
      </label>
      <RangeSetting
        label={t("ui.6d8e2f52b8c9")}
        value={Number(settings["appearance/panelOpacity"] ?? 0.94)}
        min={0}
        disabled={busy}
        commit={(value) => save("appearance/panelOpacity", value)}
      />
      <p className="appearance-note">{t("ui.04f2d907bdb0")}</p>
    </div>
  );
}
