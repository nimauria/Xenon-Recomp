import type { ReactNode } from "react";
import type { Tone } from "../status";
const glyphs: Record<Tone, ReactNode> = {
  ok: <circle cx="6" cy="6" r="4" />,
  warning: <path d="M6 1.5 11 10.5H1z" />,
  danger: <path className="signal-stroke" d="M2.5 2.5l7 7m0-7-7 7" />,
  info: <path d="M6 1 11 6 6 11 1 6z" />,
  neutral: <circle className="signal-stroke" cx="6" cy="6" r="3.8" />,
  paused: <path d="M2.5 2.5h7v7h-7z" />,
  progress: (
    <>
      <circle className="signal-stroke" cx="6" cy="6" r="3.8" />
      <path d="M6 2.2a3.8 3.8 0 0 1 0 7.6z" />
    </>
  ),
};
/** Status glyph. Always place it beside a text label; the glyph is decorative. */
export function Glyph({ tone }: { tone: Tone }) {
  return (
    <svg
      className={`signal-glyph tone-${tone}`}
      viewBox="0 0 12 12"
      aria-hidden="true"
      focusable="false"
    >
      {glyphs[tone]}
    </svg>
  );
}
export function Signal({
  tone,
  children,
}: {
  tone: Tone;
  children: ReactNode;
}) {
  return (
    <span className={`signal tone-${tone}`}>
      <Glyph tone={tone} />
      <span>{children}</span>
    </span>
  );
}
