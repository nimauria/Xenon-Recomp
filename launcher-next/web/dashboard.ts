import type { Game, Snapshot } from "../contracts/launcher";
import { activityTime } from "./activity";
import { isActiveJob } from "./jobs";
import type { Tone } from "./status";

export function greetingKey(hour: number) {
  const period =
    hour < 5
      ? "night"
      : hour < 12
        ? "morning"
        : hour < 18
          ? "afternoon"
          : "evening";
  return `home.greeting.${period}`;
}
/**
 * The game the dashboard offers to continue: the one with the newest recorded
 * session. Nothing is offered until real activity exists; test-host activity is
 * recorded separately and never sets `lastPlayed`.
 */
export function continueCandidate(games: Game[]) {
  return games
    .filter((game) => activityTime(game.lastPlayed) > 0)
    .sort((a, b) => activityTime(b.lastPlayed) - activityTime(a.lastPlayed))[0];
}
export interface StatusRow {
  id: "runtime" | "services" | "operations" | "notifications" | "safeMode";
  label: string;
  value: string;
  count?: number;
  tone: Tone;
}
/** Launcher status as message keys, derived only from the current snapshot. */
export function statusRows(state: Snapshot): StatusRow[] {
  const running = state.jobs?.filter(isActiveJob).length ?? 0;
  const unread = state.notifications?.filter((n) => !n.read).length ?? 0;
  const rows: StatusRow[] = [
    {
      id: "runtime",
      label: "ui.109311589787",
      ...(!state.capabilities.runtime
        ? { value: "ui.98b1024757db", tone: "neutral" as const }
        : state.session?.fixture
          ? { value: "ui.9246b3d83911", tone: "info" as const }
          : { value: "runtime.configured", tone: "ok" as const }),
    },
    {
      id: "services",
      label: "home.status.services",
      ...(state.mode === "preview"
        ? { value: "ui.352da55ba74a", tone: "info" as const }
        : { value: "ui.9abee42d2dd8", tone: "ok" as const }),
    },
    {
      id: "operations",
      label: "home.status.operations",
      value: running ? "home.status.running" : "home.status.idle",
      count: running,
      tone: running ? "progress" : "neutral",
    },
    {
      id: "notifications",
      label: "home.status.notifications",
      value: unread ? "home.status.unread" : "home.status.read",
      count: unread,
      tone: unread ? "info" : "neutral",
    },
  ];
  if (state.recovery?.safeMode)
    rows.push({
      id: "safeMode",
      label: "home.status.safeMode",
      value: "home.status.on",
      tone: "warning",
    });
  return rows;
}
