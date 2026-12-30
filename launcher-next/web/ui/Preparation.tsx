import type { Job } from "../../contracts/launcher";
import { t, tText } from "../localization";
import { isActiveJob } from "../jobs";
import { useLauncher } from "./context";

/** The newest preparation per game, while it runs or until its failure is retried. */
export function preparationJobs(jobs: Job[]): Job[] {
  const latest = new Map<string, Job>();
  for (const job of jobs)
    if (job.kind === "game.prepare") latest.set(job.gameId ?? job.id, job);
  return [...latest.values()].filter(
    (job) => isActiveJob(job) || job.state === "failed" || !!job.warning,
  );
}

export function PreparationPanel() {
  const { state, busy, action, navigate } = useLauncher();
  return (
    <>
      {preparationJobs(state.jobs ?? []).map((job) => (
        <section
          key={job.id}
          className={`session-panel${job.state === "failed" ? " session-failed" : ""}`}
          aria-label={t("prepare.title")}
        >
          <div>
            <strong>{job.title}</strong>
            <span role="status">
              {isActiveJob(job)
                ? `${job.phase ?? ""} · ${job.progress}%`
                : tText(job.state)}
            </span>
            {isActiveJob(job) && (
              <progress
                max={100}
                value={job.progress}
                aria-label={t("prepare.progress", { name: job.title })}
              />
            )}
            {job.error && <p role="alert">{tText(job.error)}</p>}
            {job.warning && <p role="alert">{tText(job.warning)}</p>}
          </div>
          {job.canCancel && (
            <button
              disabled={busy}
              onClick={() => void action("jobs.cancel", { id: job.id })}
            >
              {t("prepare.cancel")}
            </button>
          )}
          {job.canRetry && (
            <button
              disabled={busy}
              onClick={() => void action("jobs.retry", { id: job.id })}
            >
              {t("prepare.retry")}
            </button>
          )}
          <button onClick={() => navigate("Downloads")}>
            {t("prepare.details")}
          </button>
        </section>
      ))}
    </>
  );
}
