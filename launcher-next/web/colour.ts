/** Small sRGB helpers for deriving theme roles from six-digit hexadecimal colours. */
export function rgb(hex: string) {
  return [1, 3, 5].map((offset) => parseInt(hex.slice(offset, offset + 2), 16));
}
/** `weight` is the share of `a` in the result. */
export function mix(a: string, b: string, weight: number) {
  const left = rgb(a),
    right = rgb(b);
  return (
    "#" +
    left
      .map((v, i) =>
        Math.round(v * weight + right[i] * (1 - weight))
          .toString(16)
          .padStart(2, "0"),
      )
      .join("")
  );
}
export function luminance(hex: string) {
  const values = rgb(hex).map((v) => {
    const c = v / 255;
    return c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4;
  });
  return values[0] * 0.2126 + values[1] * 0.7152 + values[2] * 0.0722;
}
export function contrast(a: string, b: string) {
  const [high, low] = [luminance(a), luminance(b)].sort((x, y) => y - x);
  return (high + 0.05) / (low + 0.05);
}
/**
 * Returns `colour`, moved towards `toward` only as far as needed to reach
 * `minimum` contrast against every background. `toward` is the theme's text
 * colour, which already contrasts with its surfaces.
 */
export function ensureContrast(
  colour: string,
  backgrounds: string[],
  minimum: number,
  toward: string,
) {
  const passes = (candidate: string) =>
    backgrounds.every((bg) => contrast(candidate, bg) >= minimum);
  for (let weight = 1; weight > 0; weight -= 0.05) {
    const candidate = weight === 1 ? colour : mix(colour, toward, weight);
    if (passes(candidate)) return candidate;
  }
  return toward;
}
