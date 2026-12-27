<p align="center">
  <img src="assets/AppIcon.png" alt="SpatterShot logo" width="120" />
</p>

<h1 align="center">SpatterShot</h1>

<p align="center">
  <strong>0-Network macOS &amp; Windows GPU auto-redact screenshot studio.</strong>
</p>

SpatterShot captures screen areas, windows, full displays, scrolling views, clipboard images, or local files, detects sensitive data locally with native OS OCR (Apple Vision on macOS, Windows.Media.Ocr on Windows), and renders crisp GPU annotations with zero network access and metadata-free exports.

<p align="center">
  <img src="assets/preview-editor.png" alt="SpatterShot GPU Editor with Auto-Redact and Annotations" width="49%" />
  <img src="assets/preview-preferences.png" alt="SpatterShot Tabbed Preferences and Hotkey Recorder" width="49%" />
</p>

## Platform Support

| Platform | Status | Graphics & OCR | Packaging |
|---|---|---|---|
| **macOS 13+ (`arm64`)** | Ready (v1.0.0) | Metal GPU + Apple Vision OCR | `.app`, `.dmg`, Homebrew Cask |
| **Windows 10/11 (`x86_64`)** | Ready (v1.0.0) | Native GPU + WinRT `SpatterShotOcr.dll` | Portable `.zip`, Inno Setup `.exe` |
| **Linux** | Planned (85-symbol ABI stub) | POSIX compile stub (`macos/linux_bridge_stubs.c`) | Not packaged yet |

## Key Features

- **Local Auto-Redact (Zero Cloud):** Detects API keys, JWTs, auth tokens, emails, IPv4 addresses (ignoring RFC 5737 doc ranges), credit cards (Luhn), URL credentials, phone numbers, TR/EU IBANs (Mod-97), cross-line wrapped secrets, and opt-in home paths (`/Users/`, `/home/`, `C:\Users\`). Supports `Solid` (irreversible default), `Pixelate`, and `Blur`.
- **OCR Privacy Masking:** Copying OCR text automatically masks detected secrets as `[REDACTED:<kind>]` by default (configurable in Preferences).
- **Interactive Radial Quick Access (Default) + Corner Card:** Captures open a 6-slice donut radial menu centered at the cursor (`Copy`, `Save`, `OCR`, `Edit`, `Pin`, `Delete`) with live hover pop-out and single-key shortcuts (`C/S/O/E/P/Del/Esc`). Switchable to Corner Card in Preferences.
- **10 Fast GPU Annotation Tools:** `Select`, `Redact`, `Arrow`, `Box`, `Mark` (highlighter), `Text` (UTF-8 / Turkish support), `Step` badges, `Spotlight` focus mask, `Freehand`, and `Crop`.
- **Beautify Framing:** `Gradient`, `Custom Image`, `Blurred`, and `Transparent` backgrounds with aspect presets (`Auto`, `16:9`, `4:3`, `1:1`), corner radius, padding, and shadow.
- **Capture Modes:** Area, Window, Fullscreen, Previous Area, Countdown Timer (`3s` / `5s`), and **Scrolling Capture** with vertical stitching and sticky header/footer detection.
- **Pinned Floating Windows:** Up to 8 concurrent always-on-top pinned screenshots with scroll-wheel opacity control and Privacy Shield (`NSWindowSharingNone` / `WDA_EXCLUDEFROMCAPTURE`).
- **Tabbed Preferences & Live Hotkey Recorder:** 4 tabs (`Shortcuts`, `Redaction`, `Frame`, `Export`) with 7 global shortcut slots (`Area`, `Fullscreen`, `Prev Area`, `Scroll`, `Capture OCR`, `Capture Copy`, `Capture Pin`), live key-combo recording, and conflict detection.
- **40-Step Undo/Redo & 5-Capture History:** Full document snapshots including annotations, auto-redacts, crop, and frame settings.
- **Privacy-First Exports:** Clean EXIF/metadata-free `PNG` and `JPEG` with wall-clock filenames (`spattershot-YYYY-MM-DD_HH-MM-SS`), optional `@1x` web sizing, OneDrive/missing-folder safe saving, and clipboard privacy flags.

## Install

### macOS (Apple Silicon, macOS 13+)

**Via Homebrew:**

```bash
brew tap ahmethacibalgil/tap
brew install --cask spattershot
```

**Or Manual DMG:**

1. Download `SpatterShot-1.0.0-arm64.dmg` from [GitHub Releases](https://github.com/ahmethacibalgil/spattershot/releases/latest) (verify checksum against `SpatterShot-1.0.0-arm64.dmg.sha256`).
2. Drag `SpatterShot.app` into `/Applications`.
3. Because v1.0.0 is ad-hoc signed (not Apple notarized yet), remove the quarantine flag once:

```bash
xattr -dr com.apple.quarantine /Applications/SpatterShot.app
```

4. Launch SpatterShot. Grant **Screen Recording** permission when prompted (includes `Open Settings`, `Check Again`, `Restart App`, and `Try Capture Anyway` actions).
   - **Accessibility / Post Events** is optional and only required if you enable auto-scroll during Scrolling Capture.

### Windows (Windows 10/11 x86-64)

**Via Scoop:**

```powershell
scoop bucket add ahmethacibalgil https://github.com/ahmethacibalgil/scoop-bucket
scoop install spattershot
```

**Or Manual Installer / Portable:**

- **Installer:** Run `SpatterShot-1.0.0-windows-x86_64-setup.exe` from [GitHub Releases](https://github.com/ahmethacibalgil/spattershot/releases/latest) (verify `.sha256`). Includes `SpatterShotOcr.dll`, Start Menu shortcut, optional Desktop icon, Launch at Login, and **Open With** image integration.
- **Portable:** Extract `SpatterShot-1.0.0-windows-x86_64.zip` and run `SpatterShot.exe` (keep `SpatterShotOcr.dll` beside it for local WinRT OCR).
- Unsigned builds trigger **Microsoft Defender SmartScreen** until code-signed; verify downloads against `.sha256`.
- On Turkish-Q keyboards, prefer `Ctrl+Shift+4`, `Ctrl+Shift+S`, or `PrintScreen` instead of `Ctrl+Alt+<key>` (AltGr).

## 0-Network Guarantee

- `app/package.blood` declares `caps: [.Fs, .Process, .Stdio, .Env]` and omits `.Net`.
- Temporary capture and session files live only in user-private directories (`~/.cache/spattershot/` on macOS with `0700`, `%LOCALAPPDATA%\SpatterShot\` on Windows) and are deleted immediately after loading.
- **macOS verification:** `scripts/bundle_macos.sh` runs `otool -L` and rejects any network framework (`CFNetwork`, `Network.framework`, `WebKit`, `NSURLSession`, `libcurl`, `libssl`).
- **Windows verification:** `scripts/build_windows.ps1` inspects PE imports: `SpatterShotOcr.dll` and our Win32 bridge link zero network libraries (including zero `ws2_32.dll`), and `SpatterShot.exe` rejects `winhttp.dll`, `wininet.dll`, `urlmon.dll`, `dnsapi.dll`, and `mswsock.dll` (note: Blood's Windows `std` runtime links `ws2_32.dll` at the toolchain level, while `app/package.blood` omits `.Net` so application code cannot open network connections).

## Build From Source

### macOS

Requires Blood `v0.0.23` (`~/.local/blood/blood`) and Xcode Command Line Tools:

```bash
blood pkg fetch
cd app && blood test
cd .. && ./scripts/bundle_macos.sh
./scripts/package_dmg.sh
```

For local development without losing macOS Screen Recording permissions on rebuild, run `./scripts/setup_dev_cert.sh` once and trust `SpatterShot Local Dev` for Code Signing in Keychain Access.

### Windows

Requires Blood `v0.0.23` (`blood-0.0.23-windows-x86_64.zip`), MSVC (`cl.exe`) or `clang` with Windows 10/11 SDK, and optionally Inno Setup 6 (`ISCC.exe`):

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build_windows.ps1 -RequireOcrDll
powershell -ExecutionPolicy Bypass -File .\scripts\package_windows.ps1 -RequireOcrDll
```

## Author & License

Created by **Ahmet Faruk Hacıbalgil**. MIT License, see [LICENSE](LICENSE).
