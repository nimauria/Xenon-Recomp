/**
 * The creator's Ko-fi page. The launcher only ever hands this address to the
 * operating system's default browser; nothing is fetched or embedded from it.
 */
export const koFiUrl = "https://ko-fi.com/nimauria";
export const koFiIntent = {
  type: "action",
  name: "system.openUrl",
  data: { url: koFiUrl },
} as const;
export type SupportSection = "help" | "donate";
export function supportSection(requested?: string): SupportSection {
  return requested === "donate" ? "donate" : "help";
}
export function openKoFi(
  action: (name: string, data?: Record<string, unknown>) => Promise<boolean>,
) {
  return action(koFiIntent.name, { ...koFiIntent.data });
}
