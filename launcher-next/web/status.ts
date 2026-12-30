/**
 * Horizon status tones. Each tone has its own glyph shape (see `ui/Signal.tsx`)
 * so state never depends on colour alone. Inputs are the untranslated wire
 * states, never display text.
 */
export type Tone =
  "ok" | "warning" | "danger" | "info" | "neutral" | "paused" | "progress";
export function jobTone(state: string): Tone {
  if (state === "completed") return "ok";
  if (state === "failed") return "danger";
  if (state === "interrupted") return "warning";
  if (state === "cancelled") return "neutral";
  if (state === "queued") return "paused";
  return ["running", "committing", "cancelling"].includes(state)
    ? "progress"
    : "info";
}
export function sessionTone(state: string): Tone {
  if (state === "running") return "ok";
  if (state === "failed" || state === "crashed") return "danger";
  if (["stopped", "idle", "exited"].includes(state)) return "neutral";
  return ["unavailable", "unknown"].includes(state) ? "warning" : "progress";
}
