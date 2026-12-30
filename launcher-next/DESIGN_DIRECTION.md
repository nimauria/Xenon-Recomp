# Xenon desktop design direction

Agreed direction, 28 October 2026: combine Steam's desktop structure, GOG GALAXY's collection browsing and COGBox's focused game/controller flow, expressed through Xenon's existing branding and theme system.

Use this hierarchy across the current launcher. Implementation evidence and remaining acceptance gates are consolidated in [MIGRATION_STATUS.md](MIGRATION_STATUS.md); new features need their own scope and validation.

| Reference | Apply to Xenon |
|---|---|
| Steam | Persistent shell; clear Home versus Library; selected-game detail/action area; recent-game shelves and unobtrusive operation status |
| GOG GALAXY | Clean cover-grid browsing; useful search/filter/sort; consistent metadata and collection density; a strong sense of a personal local collection |
| COGBox | Optional focused box carousel; prominent Play and game-settings actions; controller-friendly focus/back behaviour; understandable content/setup failures |
| Existing Xenon | Original themes/backgrounds, accent customisation, profiles, generic module-driven settings, accessibility and honest runtime capabilities |

These references shape structure and behaviour. The visual language is [Nimauria Horizon](#visual-language-nimauria-horizon).

## Page responsibilities

- Home is the dashboard: recent real activity, recently added games, favourites and useful launcher status. Use a Continue action only when real session data justifies it.
- Library is the complete collection. Offer Focused, Grid and Carousel presentations over one authoritative data model. Keep selection, filtering and Play/Manage actions consistent between modes.
- Game details keep the primary actions together and group Overview, Add-ons, Module settings, Captures and advanced Properties by purpose.
- Modules and Profiles belong to management. Avoid exposing module installation machinery as normal game-library browsing.
- Downloads is the operation centre; its progress remains reachable from the application shell.
- Settings and Support stay at the bottom of navigation. Developer filesystem/network tools remain an optional group.

Navigation order: Browse (Home, Library, Discover, Captures), Manage (Modules, Profiles), Activity (Downloads, Updates), optional Developer tools, then Settings/Support. Preserve saved startup-page preferences. Discover owns catalogue browsing, Modules owns installed module management, Downloads owns operations and ready packages, and Updates owns release discovery and update actions. Current implementation evidence is in [MIGRATION_STATUS.md](MIGRATION_STATUS.md).

## Visual language: Nimauria Horizon

Adopted 4 December 2026. The launcher uses Nimauria Horizon, the creator's signature design language, for typography, spacing, surfaces, components, motion and accent handling.

### Sources reviewed

The creator's other apps and sites were read as design references: the Horizon 2.0 token set, component styles and migration notes used by the Nimauria admin console (those notes name Project Xenon as a migration target), a Discord bot dashboard that ships a Horizon product profile, the portfolio and studio design system documents, the company site and server panel theme design notes, the brand notes, and a desktop control app.

| Aspect | Finding |
| --- | --- |
| Shared | Deep midnight navy or pearl surfaces; amethyst as the lead colour with moon-silver, starlight and small gold details; serif display type over a plain sans body; fine borders, soft edge light and layered elevation; restrained filigree linework; status shown with a shape and text; short, purposeful motion that stops for reduced motion; high contrast removes decoration |
| Differs | The desktop control app uses a separate teal-to-violet aurora with the Windows system font and larger radii; the portfolio and the bot dashboard tune their own surface and accent values; the company site and server panel add product-specific navigation |
| Chosen | Horizon 2.0: the most widely shared set, with explicit migration notes for this project. The control app's aurora survives as a background variant and as the teal-to-accent progress bar |

### What the launcher uses

- Type: Cormorant Garamond for page, dialog and brand titles (never figures), Manrope for body text and figures, JetBrains Mono for tracked uppercase labels.
- Shape and space: a 4 px grid and corner steps of 5/8/12/14 px for chip, control, panel and dialog. The saved soft and square corner choices keep their own smaller steps.
- Colour roles: surfaces, text, accent, a secondary (focus and information) colour and gold. `web/appearance.ts` derives the roles a palette does not define and holds text roles to WCAG contrast on every surface of that palette, including custom accents.
- Surfaces: edge light and three elevation steps, a frosted command bar when panel transparency allows it, one crystal-edged focal panel per view, and thin filigree on structure only.
- Status: a distinct glyph shape beside the words (`web/ui/Signal.tsx`).
- Motion: one duration per intent (press 80, hover 120, selection 160, navigation 220, panel 260, data change 320 ms) plus CSS-only travelling light. Reduced motion zeroes all of it. Minimal decoration keeps threads static; high contrast removes ornament and the backdrop.

Styles are split under `web/styles/` and imported by `web/style.css`; shared scales are in `web/styles/tokens.css`.

### Themes

`ui/theme` still defaults to System, which now resolves to Horizon Midnight (dark) or Horizon Pearl (light). Every earlier explicit choice stays selectable and keeps its saved value; safe mode still forces Xenon Dark.

| Theme | Adaptation |
| --- | --- |
| Horizon Midnight, Horizon Pearl | New signature palettes with filigree, constellation and aurora backgrounds drawn as local vectors. Defined in `contracts/horizon.json` |
| Xenon Dark, Carbon, Industrial | Original window, surface and accent colours, raster backgrounds and decorative SVGs, now with Horizon type, shape, components, status glyphs and motion |
| Light | Original palette with the same component language; it has no raster art |

`contracts/appearance.json` stays the converted legacy catalogue. New signature data lives in `contracts/horizon.json`, which the converters merge into the settings catalogue and never overwrite.

### Assets and licences

Fonts come from the pinned `@fontsource-variable` packages for Cormorant Garamond, Manrope and JetBrains Mono (SIL Open Font License 1.1). They are bundled into the web build, and `scripts/collect-licenses.mjs` copies their licences into the shipped notices. The filigree, background scenes, status glyphs and support mark are original vectors written for this launcher. Nothing is fetched from a font service or CDN.

## Support the creator

Support has two sections, "Help and diagnostics" and "Support me on Ko-fi", also reachable from command search. The Ko-fi section is plain local copy, a button and the address. The button hands `https://ko-fi.com/nimauria` to the existing `system.openUrl` action, which opens the system browser and accepts HTTPS addresses only. The launcher embeds no Ko-fi widget, art, script or tracker, and the page works offline apart from the visit itself. Browser preview cannot open links, so it offers copying the address. Support is optional; no feature depends on it.

## Shared visual rules

Use one set of semantic CSS tokens and accessible components. Each theme supplies its own surfaces and decorative art. User accents recolour controls/vector branding; theme raster art remains specific to its palette. Module-provided cover/hero art belongs to games and remains optional.

Use restrained desktop spacing and readable text. Prefer a clear selected-game area over oversized empty artwork boxes. Keep actions discoverable by keyboard/controller as well as mouse. Collapse layout columns at narrow widths and increased text scale. Virtualize large collections and load art asynchronously without blanking valid images.

A coherent Xenon interface takes priority over reproducing individual applications pixel for pixel. Reference product behaviour and hierarchy; retain Xenon's own assets and implementation.

## Planned product follow-ups

Per-game settings, explicit install actions, the populated developer demo and the first Discover/Home refinement exist. Runtime-host integration is connected; live preparation/content/service work is tracked in [INTEGRATION.md](INTEGRATION.md).

The remaining product ideas are planned, not implemented:

1. Saved library views/collections with per-profile queries, sorting and filters; renaming or deleting a collection must not move game files.
2. A Storage page combining managed destinations, cache locations and available space, with background size scans and explicit move previews.
3. A selected-game workspace grouping Overview, Game settings, Add-ons and Captures around a stable header, with controller focus and unsaved-change guards.
4. A single-step package workflow chaining release check, verified download and explicit installation through persisted jobs, with cancellation/retry and interrupted-state recovery.

Release acceptance remains in [MIGRATION_STATUS.md](MIGRATION_STATUS.md#remaining-acceptance). Save backups or mod management need separate scope. New pages should consolidate a real workflow. These product follow-ups do not implement renderer features or live Xenon providers.

## References reviewed

- Steam's library organisation, recent games and collections: https://store.steampowered.com/libraryupdate/?l=english
- GOG GALAXY's library filtering, sorting, visual customisation and saved views: https://www.gog.com/galaxy
- COGBox's documented box carousel, per-game settings and controller navigation: https://github.com/Shagg88/COGBox

COGBox's README and per-game settings source were reviewed for hierarchy and behaviour; its implementation has not been fully audited. Reference ideas do not establish that an equivalent Xenon capability has been implemented or verified.
