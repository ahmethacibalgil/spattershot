# SpatterShot

**0-Network macOS Metal GPU auto-redact screenshot studio.**

SpatterShot captures screen areas, windows, clipboard images, or local files, detects sensitive data locally with Apple Vision OCR, and renders crisp Retina annotations on the GPU with zero network access and metadata-free exports.

## Requirements

- macOS 13.0+ (Ventura or newer)
- Apple Silicon (`arm64`)

## Install

1. Download `SpatterShot-1.0.0-arm64.dmg` (verify checksum against `SpatterShot-1.0.0-arm64.dmg.sha256`).
2. Drag `SpatterShot.app` into `/Applications`.
3. Because v1.0.0 is ad-hoc signed (not Apple notarized yet), remove the quarantine flag once:

```bash
xattr -dr com.apple.quarantine /Applications/SpatterShot.app
```

4. Launch SpatterShot. On first launch, the window opens directly with a shortcut guide and a one-click **Open Privacy Settings** button for macOS Screen Recording permission. After granting permission and selecting **Quit & Reopen**, SpatterShot resumes right where you left off.

## Key Features

- **Local Auto-Redact (Apple Vision OCR):** Detects API keys, JWTs, auth tokens, emails, IPv4 addresses, credit cards, URL credentials, phone numbers, TR/EU IBANs, and opt-in home paths. Supports `Solid` (irreversible default), `Pixelate`, and `Blur`.
- **Fast GPU Annotation Tools:** `Select`, `Redact`, `Arrow`, `Box`, `Mark` (highlighter), `Text` (native CoreText SF Pro with full UTF-8 / Turkish support), `Step` badges, `Spotlight` focus mask, `Freehand`, and `Crop`.
- **Capture Modes:** Area, Window, Fullscreen, Previous Area, Countdown Timer (`3s` / `5s`), and **Scrolling Capture** with vertical stitching (sticky header/footer detection).
- **Floating Overlays:** **Quick Access** corner card after capture and up to 8 concurrent **Pinned** always-on-top screenshot windows with Privacy Shield support.
- **Interactive Post-Placement Editing:** Click any placed annotation or auto-redact box to move, resize, restyle, recolor, duplicate (`Cmd+D`), reorder (`Back` / `Fwd`), or delete.
- **40-Step Full Snapshot Undo/Redo:** Includes annotations, auto-redacts, `Crop`, and `Beautify` frame settings.
- **5-Capture History:** Switch across recent captures without overwriting earlier work.
- **Privacy-First Exports:** Clean EXIF/metadata-free `PNG` and `JPEG` with local wall-clock filenames (`spattershot-YYYY-MM-DD_HH-MM-SS`), optional `@1x` web sizing, and clipboard privacy flags (`org.nspasteboard.TransientType` / `ConcealedType`).
- **macOS Integration:** Menu bar icon, single-instance protection, configurable global hotkey presets with conflict detection, Finder **Open With**, `Cmd+O` file picker, and **Launch at Login** (`SMAppService`).

## Permissions

- **Screen Recording (required):** Used for area, window, fullscreen, and scrolling captures.
- **Accessibility / Post Events (optional, Scrolling Capture auto-scroll only):** Required only if you enable automatic wheel scrolling via `CGEventPost`; manual scrolling capture works without it.

## 0-Network Guarantee

- The app package (`app/package.blood`) declares `caps: [.Fs, .Process, .Stdio, .Env]` and omits `.Net`.
- Temporary capture and permission-resume files live only inside user-private `0700` directories (`~/.cache/spattershot/tmp` and `~/.cache/spattershot/session`), and one-shot resume files are deleted immediately after loading.
- Release binary linkage (`otool -L SpatterShot.app/Contents/MacOS/SpatterShot`) contains zero network frameworks (`Vision`, `AppKit`, `CoreGraphics`, `CoreText`, `ImageIO`, `Foundation`, `UniformTypeIdentifiers`, `ServiceManagement`, `Metal`, `QuartzCore`, `Carbon`, `CoreVideo`, `IOSurface`).
- Note: `scripts/entitlements.plist` sets `network.client` and `network.server` to `false` as a declaration of intent; non-App-Store Hardened Runtime builds rely on the compiler capability omission and verified binary linkage above rather than App Sandbox enforcement.

## Build From Source

Requires the Blood compiler (`~/.local/blood/blood`) and Xcode Command Line Tools on macOS:

```bash
cd app && blood test
./scripts/bundle_macos.sh
./scripts/package_dmg.sh
```

## Windows (In Progress — Full Feature Parity)

The repository includes a Windows native bridge in `windows/` (synced into `macos/win_bridge_*.c` for Blood's `windows: Link` target) and a minimal POSIX stub bridge in `macos/linux_bridge_stubs.c` matching the full **85-symbol ABI** of `macos/macos_bridge.h`:

- `windows/bridge_ocr.c` + `windows/winrt_ocr.cpp` — async/sync OCR worker loading standalone C++/WinRT wrapper `SpatterShotOcr.dll` (`LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32`, ABI v1, static `/MT` CRT, Turkish/English language fallback, locale-independent JSON, STA→MTA safe)
- `windows/bridge_image.c` — WIC decode/encode (local helpers isolated from global decoder state), metadata-free WIC JPEG encode, bilinear subrect resampling, GDI UTF-8/Turkish text rendering, and per-monitor DPI scale helpers
- `windows/bridge_tray.c` — `Shell_NotifyIconW` tray, Win32 Clipboard read/write (`PNG`, premultiplied `CF_DIBV5`, opaque 24-bit `CF_DIB`) with privacy exclusion flags, Named Mutex single-instance lock with raise-to-front, `GetOpenFileNameW` picker, Registry Launch at Login, `localtime_s` timestamps, and embedded `AppIcon.ico` loading
- `windows/bridge_overlay.c` — DPI-scaled Quick Access overlay (Radial pie donut + Corner Card) and thread-safe event queue
- `windows/bridge_capture.c` — virtual-screen region picker (with crosshair, dimensions, and `Esc` fallback), interactive window-under-cursor bounds (`DwmGetWindowAttribute`, skipping own PID), countdown HUD, `WHEEL_DELTA`-scaled `SendInput` scroll wheel, DPI-clamped scrolling capture HUD, multi-monitor detection, and GDI/BitBlt capture helpers
- `windows/bridge_pins.c` — up to 8 concurrent borderless always-on-top pinned windows (aspect-ratio-safe min clamp, dark-slate `HALFTONE` paint, double-click to edit, `WDA_EXCLUDEFROMCAPTURE` privacy shield)
- `macos/linux_bridge_stubs.c` — minimal POSIX/Linux stub backend (`localtime_r`, `nanosleep`, safe no-op fallbacks) so Blood's `linux: Link` target resolves all 85 symbols without network libraries

Requirements on Windows 10/11 x86-64:

- Blood `v0.0.23` (`blood-0.0.23-windows-x86_64.zip`, experimental in 0.x)
- `clang` (LLVM) or MSVC (`cl.exe`) with Windows 10/11 SDK (`build_windows.ps1` auto-discovers MSVC via `vswhere.exe`)
- Inno Setup 6 (`ISCC.exe`) for building the `.exe` installer (optional for Portable `.zip` only)

Build and package both **Portable ZIP** and **Inno Setup installer**:

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build_windows.ps1
powershell -ExecutionPolicy Bypass -File .\scripts\package_windows.ps1
```

Outputs in `dist\`:

- `SpatterShot-1.0.0-windows-x86_64.zip` + `.sha256` (Portable, includes `SpatterShot.exe` + `SpatterShotOcr.dll`)
- `SpatterShot-1.0.0-windows-x86_64-setup.exe` + `.sha256` (Inno Setup installer with `SpatterShotOcr.dll`, Start Menu shortcut, optional Desktop icon, Launch at Login, and **Open With** image integration)

Notes:
- Unsigned Windows executables trigger a **Microsoft Defender SmartScreen** warning until code-signed; verify downloads using the accompanying `.sha256` checksum.
- `scripts/build_windows.ps1` and `scripts/package_windows.ps1` automatically embed `assets/AppIcon.ico` as Win32 resource `#1` and patch the PE subsystem to GUI (`2`) so no console window flashes on launch (set `SPATTERSHOT_DEBUG_CONSOLE=1` or pass `-ConsoleSubsystem` for debugging).
- On Turkish-Q keyboards, avoid `Ctrl+Alt+<key>` shortcuts because Windows maps `Ctrl+Alt` to `AltGr` characters; prefer `Ctrl+Shift+4`, `Ctrl+Shift+S`, or `PrintScreen`.
- `SpatterShotOcr.dll` links against `windowsapp.lib` + `ole32.lib` with `/MT` (static CRT) so users need zero Visual C++ Redistributable installs and zero network libraries. Pass `-RequireOcrDll` in CI/release builds to guarantee the DLL is always compiled and bundled.

### Windows Verification Checklist

- **Paths & UTF-8:** Open/save screenshots under paths with spaces and Turkish characters (e.g. `Masaüstü\örnek görüntü.png`).
- **Multi-Monitor & DPI:** Test at `125%`, `150%`, and `200%` scaling and with a secondary monitor at negative coordinates (`SM_XVIRTUALSCREEN < 0`).
- **Clipboard Interop:** Paste (`Ctrl+V`) into Paint, Word, PowerPoint, Slack/Teams (`CF_DIB`/`CF_DIBV5`), and browsers/Discord (`PNG`), and paste images *into* SpatterShot from Snipping Tool/Paint.
- **Shortcuts:** Test `Ctrl+Shift+4`, custom shortcuts (`Ctrl+Shift+S`, `PrintScreen`), conflict blocking, and rollback when another app already owns a hotkey.
- **Tray & Single Instance:** Verify bottom-right system tray icon, right-click menu, Corner Card placement, and second launch raising the existing window.
- **WinRT OCR:** Confirm Auto-Redact detects secrets with local Windows OCR language packs (pass `-DisableWinRtOcr` only when building without Windows 10/11 SDK C++/WinRT headers).
- **HDR / Fullscreen Games (Roadmap):** `BitBlt` (`CAPTUREBLT`) handles standard desktop/window capture; Windows Graphics Capture (WGC) can be added later for protected/HDR exclusive-fullscreen content.

## License

MIT. See [LICENSE](LICENSE).
