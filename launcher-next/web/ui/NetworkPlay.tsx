import { useEffect, useState } from "react";
import type { Multiplayer } from "../../contracts/launcher";
import { t } from "../localization";
import { useLauncher } from "./context";

const defaults: Multiplayer = {
  mode: "offline",
  peers: [],
  adapterAddress: "",
  displayName: "",
};

export function peerList(text: string): string[] {
  return text
    .split(/[\s,;]+/)
    .map((value) => value.trim())
    .filter(Boolean);
}

/** Co-op settings handed to the runtime host in its launch configuration. */
export function NetworkPlay() {
  const { state, busy, action } = useLauncher();
  const saved = state.multiplayer ?? defaults;
  const savedUrl = String(state.settings?.["network/baseUrl"] ?? "");
  const savedEnvironment = String(
    state.settings?.["network/environment"] ?? "Offline",
  );
  const [mode, setMode] = useState(saved.mode);
  const [peers, setPeers] = useState(saved.peers.join("\n"));
  const [adapterAddress, setAdapter] = useState(saved.adapterAddress);
  const [displayName, setName] = useState(saved.displayName);
  const [baseUrl, setUrl] = useState(savedUrl);
  const [environment, setEnvironment] = useState(savedEnvironment);
  const fingerprint = JSON.stringify([saved, savedUrl, savedEnvironment]);
  useEffect(() => {
    setMode(saved.mode);
    setPeers(saved.peers.join("\n"));
    setAdapter(saved.adapterAddress);
    setName(saved.displayName);
    setUrl(savedUrl);
    setEnvironment(savedEnvironment);
  }, [fingerprint]);
  const service = baseUrl.trim();
  const unavailable = mode === "xenonNetwork" && !service;
  return (
    <form
      className="form network-play"
      aria-label={t("coop.title")}
      onSubmit={(event) => {
        event.preventDefault();
        void action("multiplayer.save", {
          mode,
          peers: peerList(peers),
          adapterAddress: adapterAddress.trim(),
          displayName: displayName.trim(),
          baseUrl: service,
          environment,
        });
      }}
    >
      <h3>{t("coop.title")}</h3>
      <p>{t("coop.runtimeNote")}</p>
      <label>
        {t("coop.mode")}
        <select
          value={mode}
          onChange={(event) =>
            setMode(event.target.value as Multiplayer["mode"])
          }
        >
          <option value="offline">{t("coop.offline")}</option>
          <option value="systemLink">{t("coop.systemLink")}</option>
          <option value="xenonNetwork" disabled={!service}>
            {service ? t("coop.xenonNetwork") : t("coop.xenonUnavailable")}
          </option>
        </select>
      </label>
      {mode === "systemLink" && <p role="status">{t("coop.firewall")}</p>}
      {unavailable && <p role="alert">{t("coop.needsService")}</p>}
      <label>
        {t("coop.peers")}
        <textarea
          rows={3}
          value={peers}
          onChange={(event) => setPeers(event.target.value)}
        />
      </label>
      <label>
        {t("coop.adapter")}
        <input
          value={adapterAddress}
          maxLength={15}
          placeholder={t("coop.automatic")}
          onChange={(event) => setAdapter(event.target.value)}
        />
      </label>
      <label>
        {t("coop.displayName")}
        <input
          value={displayName}
          maxLength={64}
          onChange={(event) => setName(event.target.value)}
        />
      </label>
      <label>
        {t("coop.serviceUrl")}
        <input
          value={baseUrl}
          maxLength={2048}
          placeholder="https://"
          onChange={(event) => setUrl(event.target.value)}
        />
      </label>
      <label>
        {t("coop.environment")}
        <select
          value={environment}
          onChange={(event) => setEnvironment(event.target.value)}
        >
          <option value="Offline">{t("coop.environment.offline")}</option>
          <option value="Development">
            {t("coop.environment.development")}
          </option>
          <option value="Production">{t("coop.environment.production")}</option>
        </select>
      </label>
      <div className="actions">
        <button
          className="primary"
          disabled={busy || state.mode !== "native" || unavailable}
        >
          {t("coop.save")}
        </button>
      </div>
    </form>
  );
}
