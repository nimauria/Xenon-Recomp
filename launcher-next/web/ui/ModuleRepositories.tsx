import { useState } from "react";
import { t, tText } from "../localization";
import { useLauncher } from "./context";

/** Where the module catalogue comes from. The official repository can only be disabled. */
export function ModuleRepositories() {
  const { state, busy, action } = useLauncher();
  const [url, setUrl] = useState("");
  const native = state.mode === "native";
  const rows = state.moduleRepositories ?? [];
  return (
    <details className="module-repositories">
      <summary>{t("repo.title", { count: rows.length })}</summary>
      <p>{t("repo.description")}</p>
      <p className="install-hint">{t("repo.warning")}</p>
      {!native && <p>{t("repo.desktopOnly")}</p>}
      <ul>
        {rows.map((row) => (
          <li key={row.repository} aria-label={row.repository}>
            <label>
              <input
                type="checkbox"
                aria-label={t("repo.enabledFor", { name: row.repository })}
                checked={row.enabled}
                disabled={busy || !native}
                onChange={(event) =>
                  void action("repositories.enable", {
                    repository: row.repository,
                    enabled: event.target.checked,
                  })
                }
              />
              <strong>{row.repository}</strong>
              <span>
                @{row.branch} ·{" "}
                {row.official ? t("repo.official") : t("repo.thirdParty")}
              </span>
            </label>
            <span role="status">
              {t(`repo.state.${row.state}`)}
              {row.state === "ready"
                ? ` · ${t("repo.entries", { count: row.entries })}`
                : ""}
            </span>
            {row.lastError && (
              <p className="update-error">{tText(row.lastError)}</p>
            )}
            {!row.official && (
              <button
                disabled={busy || !native}
                aria-label={t("repo.removeFor", { name: row.repository })}
                onClick={() => {
                  if (
                    window.confirm(
                      t("repo.removeConfirm", { name: row.repository }),
                    )
                  )
                    void action("repositories.remove", {
                      repository: row.repository,
                    });
                }}
              >
                {t("repo.remove")}
              </button>
            )}
          </li>
        ))}
      </ul>
      <form
        className="actions"
        onSubmit={async (event) => {
          event.preventDefault();
          const value = url.trim();
          if (
            value &&
            window.confirm(t("repo.addConfirm", { name: value })) &&
            (await action("repositories.add", {
              url: value,
              acknowledgeNativeCode: true,
            }))
          )
            setUrl("");
        }}
      >
        <label>
          {t("repo.address")}
          <input
            value={url}
            maxLength={300}
            placeholder="owner/name@branch"
            onChange={(event) => setUrl(event.target.value)}
          />
        </label>
        <button disabled={busy || !native || !url.trim()}>
          {t("repo.add")}
        </button>
      </form>
    </details>
  );
}
