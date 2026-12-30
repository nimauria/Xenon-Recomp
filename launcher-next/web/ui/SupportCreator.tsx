import { useState } from "react";
import { t } from "../localization";
import { koFiUrl, openKoFi } from "../links";
import { Flourish } from "./Filigree";
import { useLauncher } from "./context";
/** An original heart and star mark; no third-party brand artwork is used. */
function Heart() {
  return (
    <svg
      className="support-mark"
      viewBox="0 0 64 64"
      aria-hidden="true"
      focusable="false"
    >
      <path
        className="support-heart"
        d="M32 54C18 44 8 35 8 24c0-7 5.4-12 12-12 5 0 9.6 3 12 7.6C34.4 15 39 12 44 12c6.6 0 12 5 12 12 0 11-10 20-24 30Z"
      />
      <path
        className="support-spark"
        d="M32 24q0 8 8 8-8 0-8 8 0-8-8-8 8 0 8-8Z"
      />
    </svg>
  );
}
export function SupportCreator() {
  const { state, busy, action } = useLauncher();
  const [copied, setCopied] = useState<boolean>();
  const native = state.mode === "native";
  return (
    <section className="card support-creator" aria-labelledby="support-creator">
      <Heart />
      <p className="eyebrow">{t("donate.eyebrow")}</p>
      <h2 id="support-creator" className="display">
        {t("donate.title")}
      </h2>
      <Flourish />
      <p className="support-free">{t("donate.free")}</p>
      <p>{t("donate.ask")}</p>
      <div className="actions">
        <button
          className="primary"
          disabled={busy || !native}
          onClick={() => void openKoFi(action)}
        >
          {t("donate.open")}
        </button>
        <button
          onClick={async () => {
            try {
              await navigator.clipboard.writeText(koFiUrl);
              setCopied(true);
            } catch {
              setCopied(false);
            }
          }}
        >
          {t("donate.copy")}
        </button>
      </div>
      <p className="path support-address">{koFiUrl}</p>
      {copied !== undefined && (
        <p role="status">
          {copied ? t("donate.copied") : t("donate.copyFailed")}
        </p>
      )}
      <small>{native ? t("donate.browser") : t("donate.preview")}</small>
      <p className="support-thanks">{t("donate.thanks")}</p>
    </section>
  );
}
