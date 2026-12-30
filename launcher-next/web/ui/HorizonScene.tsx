import { useId } from "react";
/**
 * Original vector backgrounds for the Horizon themes, coloured entirely by theme
 * roles so a user accent recolours them. Static by design: the backdrop never
 * animates behind operational screens.
 */
const stars: [number, number, number][] = [
  [1130, 96, 9],
  [982, 220, 5],
  [1168, 430, 6],
  [720, 64, 4],
  [1060, 690, 7],
  [96, 742, 5],
  [868, 540, 3],
];
const star = (x: number, y: number, r: number) =>
  `M${x} ${y - r}Q${x} ${y} ${x + r} ${y}Q${x} ${y} ${x} ${y + r}Q${x} ${y} ${x - r} ${y}Q${x} ${y} ${x} ${y - r}Z`;
function Filigree() {
  return (
    <>
      <path
        className="scene-line"
        d="M1210 -20C1090 90 1180 230 1098 330S1020 520 1120 620 1150 760 1080 840"
      />
      <path
        className="scene-line scene-faint"
        d="M1240 40C1110 150 1230 270 1140 380S1070 540 1170 660"
      />
      <path
        className="scene-line"
        d="M1098 330c-46-6-72-34-80-76 46 6 74 34 80 76Zm22 290c-48 10-86-6-108-44 46-12 84 2 108 44Zm-24-292c28-34 62-44 102-34-26 34-60 44-102 34Z"
      />
      <path
        className="scene-line scene-faint"
        d="M520-10C640 70 800 20 900 92S1060 170 1220 128M-20 700C120 640 190 730 300 716S470 650 600 740"
      />
    </>
  );
}
function Constellation() {
  const centre = { x: 1040, y: 170 };
  return (
    <>
      {[90, 168, 262, 380].map((radius, index) => (
        <circle
          key={radius}
          className={index % 2 ? "scene-line scene-faint" : "scene-line"}
          {...{ cx: centre.x, cy: centre.y, r: radius }}
          strokeDasharray={index === 1 ? "2 9" : undefined}
        />
      ))}
      <path
        className="scene-line"
        d="M1040 62v20M1040 258v20M932 170h20M1128 170h20"
      />
      <path
        className="scene-line scene-faint"
        d="M720 64 868 150 982 220 1168 430 1010 520 868 540 760 690M982 220 1130 96"
      />
      <circle className="scene-waypoint" cx="872" cy="170" r="4" />
      <circle className="scene-waypoint" cx="1040" cy="432" r="4" />
      <circle className="scene-waypoint" cx="714" cy="300" r="3" />
    </>
  );
}
function Aurora({ id }: { id: string }) {
  return (
    <>
      <defs>
        <linearGradient id={`${id}-warm`} x1="0" x2="1">
          <stop offset="0" className="scene-stop-teal" stopOpacity="0" />
          <stop offset="0.55" className="scene-stop-teal" stopOpacity="0.22" />
          <stop offset="1" className="scene-stop-accent" stopOpacity="0.3" />
        </linearGradient>
        <linearGradient id={`${id}-cool`} x1="1" x2="0">
          <stop offset="0" className="scene-stop-accent" stopOpacity="0" />
          <stop offset="0.6" className="scene-stop-accent" stopOpacity="0.18" />
          <stop offset="1" className="scene-stop-teal" stopOpacity="0.12" />
        </linearGradient>
      </defs>
      <path
        fill={`url(#${id}-warm)`}
        d="M-40 690C220 560 420 760 660 640S1010 410 1240 520V700C1030 600 900 780 660 770S260 700-40 800Z"
      />
      <path
        fill={`url(#${id}-cool)`}
        d="M-40 120C190 40 330 180 590 90S960-60 1240 70V150C1000 60 850 220 590 190S230 110-40 220Z"
      />
      <path
        className="scene-line scene-faint"
        d="M-40 690C220 560 420 760 660 640S1010 410 1240 520M-40 120C190 40 330 180 590 90S960-60 1240 70"
      />
    </>
  );
}
export function HorizonScene({
  variant,
  className,
  rich = false,
}: {
  variant: string;
  className: string;
  /** Adds the second layer of detail used by full decorations. */
  rich?: boolean;
}) {
  const id = useId().replace(/[^A-Za-z0-9_-]/g, "");
  return (
    <svg
      className={`horizon-scene ${className}`}
      data-variant={variant}
      viewBox="0 0 1200 800"
      preserveAspectRatio="xMaxYMid slice"
      aria-hidden="true"
      focusable="false"
    >
      {variant === "constellation" ? (
        <Constellation />
      ) : variant === "aurora" ? (
        <Aurora id={id} />
      ) : (
        <Filigree />
      )}
      {stars.slice(0, rich ? stars.length : 4).map(([x, y, r]) => (
        <path key={`${x}-${y}`} className="scene-star" d={star(x, y, r)} />
      ))}
    </svg>
  );
}
