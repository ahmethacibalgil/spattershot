# Changelog

## 1.0.0 - 2026-12-26

Initial public MVP release of SpatterShot (macOS 13+ Apple Silicon, 0-Network).

### Added
- Native Metal GPU screenshot studio with Retina 1:1 sharpness and live previews.
- Local Apple Vision OCR secret detection: API keys, JWTs, auth tokens, emails, IPv4, credit cards, URL credentials, phone numbers, TR/EU IBANs, and opt-in home paths.
- 8 tools: `Select`, `Redact` (`Solid` / `Pixelate` / `Blur`), `Arrow`, `Box`, `Mark` (highlighter), `Text` (CoreText SF Pro UTF-8 / Turkish with inline IME bar), `Step`, and `Crop`.
- Post-placement editing: move, resize, restyle, recolor, `Back`/`Fwd` Z-order, duplicate (`Cmd+D`), delete, and live hide-on-drag rendering.
- 40-step full snapshot Undo/Redo covering annotations, auto-redacts, `Crop`, and `Beautify` frames.
- 5-capture in-memory history switcher and floating toast notifications.
- Metadata-free `PNG` and `JPEG` export, `@1x` web sizing, and clipboard manager privacy exclusion (`TransientType` / `ConcealedType`).
- First-launch visible welcome screen, Screen Recording permission banner with one-click System Settings link, and automatic one-shot session resume after macOS **Quit & Reopen**.
- Single-instance advisory lock, Finder **Open With** AppleEvent handling, `Cmd+O` native `NSOpenPanel`, and **Launch at Login** (`SMAppService`).
- Configurable global hotkey presets with conflict detection and menu bar tray controls.
- Release packaging scripts: `scripts/bundle_macos.sh` (`dist/SpatterShot.app`) and `scripts/package_dmg.sh` (`dist/SpatterShot-1.0.0-arm64.dmg` + SHA256).
