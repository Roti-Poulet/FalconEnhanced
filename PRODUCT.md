# Product

<!-- impeccable:product-schema 1 -->

## Platform

adaptive

## Users

Minecraft: Java Edition players on Windows, Linux and macOS who own the game and play Falcon (the C++ reimplementation) through its native launcher. They open the launcher to check that the game is ready, press Play, install mods or shader packs from Modrinth, read the client log, and adjust a handful of launcher settings. It is a desktop utility they use briefly and repeatedly, before and during a play session.

## Product Purpose

The launcher is the single front door to Falcon: it signs in with Microsoft, checks ownership of Java Edition, downloads the game's assets and data tables, keeps the launcher and bundled client updated, and starts the game. Success is a player reaching a running game with as few clicks and as little waiting as possible, and finding mods, shaders and logs without leaving the window.

## Positioning

A native, statically linked launcher (C++ host + React page in the system web view, no bundled browser) that starts in about 0.3 s and carries the client, its ownership check, mod/shader installation from Modrinth and the game's data tables in one small window — with its own frameless title bar and a red-and-black identity.

## Operating Context

Desktop window, 1100 × 700 logical pixels (scales with monitor DPI), frameless with a custom title bar. The launcher talks to its C++ host over a small JSON message bridge. Real states: boot, first-run setup, sign-in (and waiting for Microsoft), home (ready, missing files, installing, running, error), not owned, no profile. The Mods, Shaders and Logs views are used while playing or debugging. The host renders the page from memory; the page may not load anything from the network (icons arrive as `data:` addresses).

## Capabilities and Constraints

- Pages and content that must stay: Home (instance overview: status, Play/Install, game files location, account, About), Mods (Modrinth search, loader filter, install, optimization-mod warning), Shaders (installed packs, Modrinth search, enable/remove), Logs (client log, refresh, copy, open folder), Settings (auto-update, keep open, folders, account sign-out, version), plus Setup and Sign-in flow screens.
- The UI must remain flat and dark: no gradients, glows, slogans or marketing copy (project rule in CLAUDE.md).
- Every existing message/method call to the host stays working; no host changes are required for a visual/layout redesign.
- The single-file build constraint stays: Vite + vite-plugin-singlefile, React 18, TypeScript, plain CSS (no Tailwind, no external fonts or images).
- Screenshots for verification come from `FalconLauncher.exe --mock <state> --screenshot <png>`; the dev host (`npm run dev` with `#home`, `#mods`, `#logs`, `#settings`, …) can also be used.
- WebView2/WebKitGTK/WKWebView targets: modern CSS only, no browser-only APIs beyond what is used today.

## Brand Commitments

- Name: Falcon. Red-and-black identity, logo `resources/falcon_icon.png` (red mark on transparent), "C++ EDITION" badge only in the game, not the launcher.
- The user asked (2026-12) for a full redesign matching Modrinth App's layout with the red-and-black theme, with navigation as sidebar pages (Home, Mods, Shaders, Logs, Settings) and a drenched red treatment (red-tinted panels and hero surfaces across the shell, not only accents).
- The user rejected gradients, glows and marketing copy as "vibecoded slop" (2026-11-14).

## Evidence on Hand

- Launcher UI source: `launcher/ui/src/` (App.tsx, styles.css, components/).
- Launcher behaviour and host API: `launcher/README.md`, `launcher/src/app.cpp`.
- Logos: `resources/falcon_icon.png` inlined in `launcher/ui/src/logo.ts`.
- No marketing claims, testimonials or screenshots are required or invented.

## Product Principles

1. Pressing Play is always the most prominent action on Home.
2. Every other job is one click away in the sidebar and never hides behind a tab inside another page.
3. State is always legible: ready, installing, running, missing, errors each have a plain label and colour.
4. Keep the surface flat, dark and red-tinted; expression comes from layout, type and colour roles, not decoration.
5. Never break the host bridge, the single-file build, or existing copy that explains real behaviour.

## Accessibility & Inclusion

- WCAG AA contrast for body text and controls; visible keyboard focus rings; switches are real checkboxes with `role="switch"`; reduced-motion respected (as today).
