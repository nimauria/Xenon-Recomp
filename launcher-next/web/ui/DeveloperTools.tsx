import { useEffect, useState } from "react";
import type { Job, Module, Snapshot } from "../../contracts/launcher";
import catalogue from "../../contracts/developer-tools.json";
import { t, tText } from "../localization";
import { isActiveJob } from "../jobs";
import { useLauncher } from "./context";

export interface ToolArgument {
  id: string;
  flag?: string;
  kind: string;
  value?: string;
  help: string;
  required?: boolean;
  requiredUnless?: string[];
  excludes?: string[];
  repeat?: boolean;
  count?: number;
  choices?: string[];
  writes?: boolean;
}
export interface ToolDefinition {
  id: string;
  type: string;
  executable: string;
  description: string;
  modifies?: boolean;
  arguments: ToolArgument[];
}
export const developerTools = catalogue.tools as ToolDefinition[];
export type ToolForm = Record<string, string | boolean>;

const multiple = (argument: ToolArgument) =>
  !!argument.repeat || (argument.count ?? 1) > 1;

/** Form state to the values object the launcher validates and turns into argv. */
export function toolValues(tool: ToolDefinition, form: ToolForm) {
  const values: Record<string, string | boolean | string[]> = {};
  for (const argument of tool.arguments) {
    const value = form[argument.id];
    if (argument.kind === "flag") {
      if (value === true) values[argument.id] = true;
    } else if (typeof value === "string" && value !== "") {
      if (!multiple(argument)) values[argument.id] = value;
      else {
        const lines = value.split(/\r?\n/).filter((line) => line !== "");
        if (lines.length) values[argument.id] = lines;
      }
    }
  }
  return values;
}
export function toolWrites(tool: ToolDefinition, form: ToolForm) {
  return (
    !!tool.modifies ||
    tool.arguments.some((argument) => argument.writes && !!form[argument.id])
  );
}
export function packageForm(state: Snapshot, module: Module): ToolForm {
  const prepared = state.games.find(
    (game) => game.preparation?.moduleId === module.id,
  )?.preparation;
  return {
    module: module.path,
    "native-extension": prepared?.nativeExtensionPath ?? "",
    name: module.name,
    "package-version": module.version,
    format: "zip",
  };
}

function ArgumentField({
  argument,
  value,
  change,
}: {
  argument: ToolArgument;
  value: string | boolean | undefined;
  change: (value: string | boolean) => void;
}) {
  const { busy, pick } = useLauncher();
  const label = argument.flag ?? argument.id;
  const type =
    argument.kind === "positional" ? (argument.value ?? "text") : argument.kind;
  const text = typeof value === "string" ? value : "";
  const browse = async (mode: "open" | "folder" | "save") => {
    const [path] = await pick(mode);
    if (!path) return;
    change(multiple(argument) && text ? `${text}\n${path}` : path);
  };
  return (
    <div className="setting-row">
      <label>
        <span>
          <code>{label}</code>
          {argument.required ? ` · ${t("dev.required")}` : ""}
          <small>{t(argument.help)}</small>
        </span>
        {type === "flag" ? (
          <input
            type="checkbox"
            aria-label={label}
            checked={value === true}
            onChange={(event) => change(event.target.checked)}
          />
        ) : type === "choice" ? (
          <select
            aria-label={label}
            value={text}
            onChange={(event) => change(event.target.value)}
          >
            <option value="">{t("dev.notSet")}</option>
            {argument.choices?.map((choice) => (
              <option key={choice} value={choice}>
                {choice}
              </option>
            ))}
          </select>
        ) : multiple(argument) ? (
          <textarea
            rows={2}
            aria-label={label}
            value={text}
            placeholder={t("dev.onePerLine")}
            onChange={(event) => change(event.target.value)}
          />
        ) : (
          <input
            aria-label={label}
            value={text}
            inputMode={type === "number" ? "numeric" : undefined}
            onChange={(event) => change(event.target.value)}
          />
        )}
      </label>
      {(type === "path" || type === "file") && (
        <button
          type="button"
          disabled={busy}
          aria-label={t("dev.browseFileFor", { name: label })}
          onClick={() => void browse(argument.writes ? "save" : "open")}
        >
          {t("dev.browseFile")}
        </button>
      )}
      {(type === "path" || type === "folder") && (
        <button
          type="button"
          disabled={busy}
          aria-label={t("dev.browseFolderFor", { name: label })}
          onClick={() => void browse("folder")}
        >
          {t("dev.browseFolder")}
        </button>
      )}
    </div>
  );
}

function ToolConfiguration() {
  const { state, busy, action, pick } = useLauncher();
  const developer = state.developer;
  const fields = [
    ["toolsDirectory", "folder", "dev.toolsDirectory"],
    ["sourceCheckout", "folder", "dev.sourceCheckout"],
    ["pythonPath", "open", "dev.pythonPath"],
    ["prepareToolPath", "open", "dev.prepareToolPath"],
  ] as const;
  return (
    <section className="card" aria-label={t("dev.locations")}>
      <h3>{t("dev.locations")}</h3>
      <p>{t("dev.locationsHelp")}</p>
      {fields.map(([key, mode, label]) => (
        <div className="setting-row" key={key}>
          <label>
            <span>
              {t(label)}
              <small>{developer?.[key] || t("dev.automatic")}</small>
            </span>
          </label>
          <button
            disabled={busy || state.mode !== "native"}
            aria-label={t("dev.chooseFor", { name: t(label) })}
            onClick={async () => {
              const [path] = await pick(mode);
              if (path) await action("developer.configure", { [key]: path });
            }}
          >
            {t("dev.choose")}
          </button>
          <button
            disabled={busy || !developer?.[key]}
            aria-label={t("dev.clearFor", { name: t(label) })}
            onClick={() => void action("developer.configure", { [key]: "" })}
          >
            {t("dev.clear")}
          </button>
        </div>
      ))}
      <p role="status">
        {developer?.prepare.available
          ? t("dev.prepareFound", { path: developer.prepare.path })
          : (developer?.prepare.problem ?? "")}
      </p>
    </section>
  );
}

function PrepareGame() {
  const { state, busy, action } = useLauncher();
  const [gameId, setGame] = useState("");
  const selected = state.games.find((game) => game.id === gameId);
  return (
    <section className="card" aria-label={t("prepare.title")}>
      <h3>{t("prepare.title")}</h3>
      <p>{t("prepare.help")}</p>
      <div className="actions">
        <label>
          {t("prepare.game")}
          <select value={gameId} onChange={(e) => setGame(e.target.value)}>
            <option value="">{t("dev.notSet")}</option>
            {state.games.map((game) => (
              <option key={game.id} value={game.id}>
                {game.title}
              </option>
            ))}
          </select>
        </label>
        <button
          disabled={busy || state.mode !== "native" || !selected}
          onClick={() => void action("game.prepare", { gameId })}
        >
          {t("prepare.start")}
        </button>
      </div>
      {selected?.preparation && (
        <p className="path">{selected.preparation.nativeExtensionPath}</p>
      )}
    </section>
  );
}

function PackageBuilder({ open }: { open: (form: ToolForm) => void }) {
  const { state } = useLauncher();
  const [moduleId, setModule] = useState("");
  const module = state.modules?.find((row) => row.id === moduleId);
  return (
    <section className="card" aria-label={t("package.title")}>
      <h3>{t("package.title")}</h3>
      <p>{t("package.noGameFiles")}</p>
      <p className="install-hint">{t("package.rights")}</p>
      <div className="actions">
        <label>
          {t("package.module")}
          <select value={moduleId} onChange={(e) => setModule(e.target.value)}>
            <option value="">{t("dev.notSet")}</option>
            {state.modules?.map((row) => (
              <option key={row.id} value={row.id}>
                {row.name} · {row.version}
              </option>
            ))}
          </select>
        </label>
        <button
          disabled={!module}
          onClick={() => module && open(packageForm(state, module))}
        >
          {t("package.fill")}
        </button>
      </div>
      {module && !packageForm(state, module)["native-extension"] && (
        <p role="status">{t("package.noPrepared")}</p>
      )}
    </section>
  );
}

function ToolRun({ job }: { job: Job }) {
  const { busy, action } = useLauncher();
  const [copied, setCopied] = useState<boolean>();
  return (
    <article className="card tool-run" aria-label={job.title}>
      <h4>{job.title}</h4>
      <p role="status">
        {tText(job.state)}
        {job.exitCode === undefined
          ? ""
          : ` · ${t("dev.exitCode", { code: job.exitCode })}`}
      </p>
      {job.error && <p className="update-error">{tText(job.error)}</p>}
      <code className="path">{job.commandLine}</code>
      {job.outputTruncated && <p>{t("dev.truncated")}</p>}
      {job.output && (
        <details open={isActiveJob(job)}>
          <summary>{t("dev.output")}</summary>
          <pre className="session-log">{job.output}</pre>
        </details>
      )}
      <div className="actions">
        {job.canCancel && (
          <button
            disabled={busy}
            onClick={() => void action("jobs.cancel", { id: job.id })}
          >
            {t("dev.cancel")}
          </button>
        )}
        <button
          onClick={async () => {
            try {
              await navigator.clipboard.writeText(job.commandLine ?? "");
              setCopied(true);
            } catch {
              setCopied(false);
            }
          }}
        >
          {t("dev.copy")}
        </button>
        <button
          disabled={busy}
          onClick={() => void action("developer.openOutput", { id: job.id })}
        >
          {t("dev.openFolder")}
        </button>
      </div>
      {copied !== undefined && (
        <p role="status">{copied ? t("dev.copied") : t("dev.copyFailed")}</p>
      )}
    </article>
  );
}

export function DeveloperTools() {
  const { state, busy, action } = useLauncher();
  const [toolId, setTool] = useState(developerTools[0].id);
  const [forms, setForms] = useState<Record<string, ToolForm>>({});
  const tool = developerTools.find((row) => row.id === toolId)!;
  const form = forms[toolId] ?? {};
  const status = state.developer?.tools.find((row) => row.id === toolId);
  const runs = (state.jobs ?? [])
    .filter((job) => job.kind === "developer.tool")
    .reverse();
  const enabled = Boolean(state.settings?.["developer/modeEnabled"]);
  useEffect(() => {
    if (!enabled) setForms({});
  }, [enabled]);
  if (!enabled) return null;
  return (
    <>
      <ToolConfiguration />
      <PrepareGame />
      <PackageBuilder
        open={(values) => {
          setForms((all) => ({ ...all, "xenon-package": values }));
          setTool("xenon-package");
        }}
      />
      <form
        className="card developer-tool"
        aria-label={t("dev.tools")}
        onSubmit={(event) => {
          event.preventDefault();
          const writes = toolWrites(tool, form);
          if (writes && !window.confirm(t("dev.confirm", { name: tool.id })))
            return;
          void action("developer.run", {
            tool: tool.id,
            values: toolValues(tool, form),
            confirmed: writes,
          });
        }}
      >
        <h3>{t("dev.tools")}</h3>
        <label>
          {t("dev.tool")}
          <select value={toolId} onChange={(e) => setTool(e.target.value)}>
            {developerTools.map((row) => (
              <option key={row.id} value={row.id}>
                {row.id}
              </option>
            ))}
          </select>
        </label>
        <p>{t(tool.description)}</p>
        <p role="status">
          {status?.available
            ? t("dev.available", { path: status.path })
            : t("dev.unavailable")}
        </p>
        {toolWrites(tool, form) && (
          <p className="install-hint">{t("dev.writes")}</p>
        )}
        {tool.arguments.map((argument) => (
          <ArgumentField
            key={`${toolId}:${argument.id}`}
            argument={argument}
            value={form[argument.id]}
            change={(value) =>
              setForms((all) => ({
                ...all,
                [toolId]: { ...all[toolId], [argument.id]: value },
              }))
            }
          />
        ))}
        <div className="actions">
          <button
            className="primary"
            disabled={busy || state.mode !== "native" || !status?.available}
          >
            {t("dev.run")}
          </button>
          <button
            type="button"
            onClick={() => setForms((all) => ({ ...all, [toolId]: {} }))}
          >
            {t("dev.resetForm")}
          </button>
        </div>
      </form>
      <section aria-label={t("dev.history")}>
        <h3>{t("dev.history")}</h3>
        {!runs.length && <p>{t("dev.noHistory")}</p>}
        {runs.map((job) => (
          <ToolRun key={job.id} job={job} />
        ))}
      </section>
    </>
  );
}
