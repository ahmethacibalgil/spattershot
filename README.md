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
- **8 Fast GPU Tools:** `Select`, `Redact`, `Arrow`, `Box`, `Mark` (highlighter), `Text` (native CoreText SF Pro with full UTF-8 / Turkish support), `Step` badges, and `Crop`.
- **Interactive Post-Placement Editing:** Click any placed annotation or auto-redact box to move, resize, restyle, recolor, duplicate (`Cmd+D`), reorder (`Back` / `Fwd`), or delete.
- **40-Step Full Snapshot Undo/Redo:** Includes annotations, auto-redacts, `Crop`, and `Beautify` frame settings.
- **5-Capture History:** Switch across recent captures without overwriting earlier work.
- **Privacy-First Exports:** Clean EXIF/metadata-free `PNG` and `JPEG`, optional `@1x` web sizing, and clipboard privacy flags (`org.nspasteboard.TransientType` / `ConcealedType`).
- **macOS Integration:** Menu bar icon, single-instance protection, configurable global hotkey presets with conflict detection, Finder **Open With**, `Cmd+O` file picker, and **Launch at Login** (`SMAppService`).

## 0-Network Guarantee

- The app package (`app/package.blood`) declares `caps: [.Fs, .Process, .Stdio, .Env]` and omits `.Net`.
- Temporary capture and permission-resume files live only inside user-private `0700` directories (`~/.cache/spattershot/tmp` and `~/.cache/spattershot/session`), and one-shot resume files are deleted immediately after loading.
- Release binary linkage (`otool -L SpatterShot.app/Contents/MacOS/SpatterShot`) contains zero network frameworks (`Vision`, `AppKit`, `CoreGraphics`, `CoreText`, `ImageIO`, `Foundation`, `UniformTypeIdentifiers`, `ServiceManagement`, `Metal`, `QuartzCore`, `Carbon`, `CoreVideo`, `IOSurface`).

## Build From Source

Requires the Blood compiler (`~/.local/blood/blood`) and Xcode Command Line Tools on macOS:

```bash
cd app && blood test
./scripts/bundle_macos.sh
./scripts/package_dmg.sh
```

## License

MIT. See [LICENSE](LICENSE).
