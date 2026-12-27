# Changelog

## 1.0.0 - 2026-12-27

Initial public release of SpatterShot (macOS 13+ Apple Silicon & Windows 10/11 x86-64, 0-Network).

### Added
- **Cross-Platform Native Bridges (85-symbol shared ABI):**
  - macOS: Metal GPU, Apple Vision local OCR, ImageIO/CoreGraphics/CoreText, NSStatusItem tray, native overlays, and `SMAppService` Launch at Login.
  - Windows: Win32/WIC/GDI native bridge, standalone C++/WinRT `SpatterShotOcr.dll` (static `/MT` CRT, dark-mode auto-invert + contrast preprocessing), `Shell_NotifyIconW` tray, `CF_DIB`/`CF_DIBV5`/`PNG` clipboard interop, PerMonitorV2 DPI, `AppIcon.ico` PE embedding, Portable ZIP, and Inno Setup `.exe` installer.
  - Linux: Full modular Wayland + X11 native backend (`macos/linux_bridge_*.c`) with `xdg-desktop-portal` / `grim`+`slurp` / X11 capture, local Tesseract async OCR (`eng`+`tur`, dark-mode auto-inversion, contrast stretching, tiling), `gdk-pixbuf`/`libjpeg`/Cairo+Pango rendering, `wl-clipboard`/`xclip`, GTK3 Quick Access overlay & floating pins, `flock` single-instance, XDG autostart, and `.deb` / `.rpm` / Arch packaging.
- **Interactive Radial Quick Access (Default) & Corner Card:** 6-slice donut radial menu at cursor with hover pop-out, single-key shortcuts (`C/S/O/E/P/Del/Esc`), and Corner Card fallback.
- **Local Auto-Redact & OCR Privacy Masking:** Detects API keys, JWTs, auth tokens, emails, IPv4 (ignoring RFC 5737 doc ranges), credit cards (Luhn), URL credentials, phone numbers, TR/EU IBANs (Mod-97), line-wrapped secrets, and opt-in home paths (`/Users/`, `/home/`, `C:\Users\`). OCR text copy masks detected secrets by default.
- **10 GPU Tools & Beautify Modes:** `Select`, `Redact` (`Solid`/`Pixelate`/`Blur`), `Arrow`, `Box`, `Mark`, `Text` (UTF-8 / Turkish), `Step`, `Spotlight`, `Freehand`, `Crop`, plus `Gradient`, `Custom Image`, `Blurred`, and `Transparent` frame backgrounds.
- **Tabbed Preferences & Live Hotkey Recorder:** 4-tab drawer (`Shortcuts`, `Redaction`, `Frame`, `Export`), 7 global capture shortcut slots (`Area`, `Fullscreen`, `Prev Area`, `Scroll`, `Capture OCR`, `Capture Copy`, `Capture Pin`), and conflict detection.
- **Capture Modes & Overlays:** Area, Window, Fullscreen, Previous Area, Countdown Timer (`3s`/`5s`), Scrolling Capture with vertical stitching, up to 8 concurrent Pinned floating windows (opacity scroll + Privacy Shield), and non-activating background HUD toasts.
- **macOS Permission UX & Packaging:** `CGRequestScreenCaptureAccess` registration, 3-button Screen Recording alert (`Open System Settings` / `Try Capture Anyway` / `Cancel`), live permission polling, `Restart App`, custom Dexter blood-slide `AppIcon.png`, stable local dev cert helper (`scripts/setup_dev_cert.sh`), `.dmg` + SHA256, and Homebrew Cask.
- **0-Network Verification & CI:** GitHub Actions matrix (`macos-latest`, `windows-latest`, `ubuntu-24.04`) verifying 0-Network linkage/PE imports, ABI parity, and Windows mirror sync.
