/**
 * Living Filigree: fine decorative threads that reinforce structure. Everything
 * here is aria-hidden and ignores the pointer. Motion is CSS only and follows
 * the root `data-filigree` attribute (animated, static or off).
 */
const flourish = "M2 18C50 18 70 4 120 8S190 18 204 12";
export function Flourish() {
  return (
    <svg
      className="filigree filigree-flourish"
      viewBox="0 0 220 24"
      aria-hidden="true"
      focusable="false"
    >
      <path className="filigree-line" d={flourish} />
      <path className="filigree-light" d={flourish} pathLength={100} />
      <path className="filigree-star" d="m212 6 2 4 4 2-4 2-2 4-2-4-4-2 4-2z" />
    </svg>
  );
}
const vine = "M7 2C31 66-5 124 21 188S39 296 11 366 25 478 13 558";
export function Vine() {
  return (
    <svg
      className="filigree filigree-vine"
      viewBox="0 0 44 560"
      preserveAspectRatio="none"
      aria-hidden="true"
      focusable="false"
    >
      <path className="filigree-line" d={vine} />
      <path
        className="filigree-line"
        d="M21 188c9-4 15-13 16-24-11 3-17 11-16 24M11 366c-5-11-6-20-1-31 7 10 8 20 1 31"
      />
      <circle className="filigree-star" cx="21" cy="188" r="1.8" />
      <circle className="filigree-star" cx="11" cy="366" r="1.8" />
    </svg>
  );
}
