---
version: 1
slug: "launcher-ui-src-app-tsx"
primary_target: "launcher/ui/src/App.tsx"
related_targets: []
---

# Launcher UI (Operate)

The Falcon Launcher window (`launcher/ui`): the desktop control surface where the player signs in, watches the game prepare, presses Play, installs mods and shaders from Modrinth, reads the log, and changes launcher settings.

- **Mode:** Operate. The visitor completes a task; the world lends type, palette, density and one signature move, never the navigation model or controls.
- **Users and job:** returning Minecraft: Java Edition players on desktop. They want to see the game is ready and press Play, or open Mods / Shaders / Logs / Settings without hunting.
- **Constraints:** 1100 × 700 frameless window in the system web view; single-file React/CSS build; no network assets; no host/bridge changes; flat and dark — no gradients, glows, slogans or marketing copy; all existing screens and states (boot, setup, sign-in, waiting, home, missing, installing, running, error, not owned, no profile, mods, shaders, logs, settings) must be served.
- **Pinned brief (user decisions, 2026-12-23):** Modrinth App desktop layout (left sidebar + large instance hero + Play button), navigation as sidebar pages (Home, Mods, Shaders, Logs, Settings, account at the bottom), drenched red treatment (red-tinted panels and hero surfaces across the shell, not only accents), red & black theme.

## Direction contract

**THESIS:** Modrinth App's operating shell in Falcon's own red and black: a standing rail at left, a solid crimson instance hero that owns the top of Home, and red-tinted panels for every job. It refuses the gray dashboard with a green accent, the horizontal toolbar, and cards nested in cards.

**OWN-WORLD:** warm near-black ground `#0c0708`, maroon-black rail `#140a0c`, red-tinted panels `#1b0f12` with hairline red borders, solid crimson hero `#8f1a26`, Falcon red `#f04452` for actions and selection, off-white text `#f7ecee`. Flat fills, hard 1 px borders, 10–12 px radii, no gradients or glows. Segoe UI Variable, Cascadia Mono for paths/logs, drawn 2 px stroke icons, pixel-art skin heads.

**STORY:** The player opens the window, sees the game ready on a crimson hero with one obvious white Play button, and knows every other job is one click in the rail; account and running state are always visible at the rail's foot.

**FIRST VIEWPORT:** a 232 px left rail: Falcon mark and wordmark at the top, then Home / Mods / Shaders / Logs as icon+label rows, Settings pinned lower, and the account card at the bottom; to the right, a crimson hero band holding a 88 px Falcon tile, "Falcon" with a version chip, "Minecraft Java Edition 26.4 · Ready to play", and on the right a large white Play button beside a folder button; below it, a two-column overview: Game files and About cards (wide, left) and the Account card (right, 300 px).

**FORM:** brief-pinned (Modrinth App layout + drenched red/black); no seed roll. Signature move: the solid crimson hero band with a white primary action, mirrored as a slim crimson header strip at the top of every other sidebar page.

**FINISH:** unreviewed and undocumented is unfinished; this build ends with the finish review, the verdict, DESIGN.md, and every shipping raster carrying its provenance.
