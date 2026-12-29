# Changelog

## 1.1.3 - 2026-12-29

### Changed
- Built with Blood 0.0.26.

### Fixed
- macOS: opening an image with SpatterShot from Finder ("Open With") works while the app is already running. Before, it said that it cannot open files in the "Image" format.
- Linux: a click on the message after a save opens the folder without going through a shell.

## 1.1.2 - 2026-12-28

### Added
- `spattershot --accuracy` measures how many made-up secrets end up covered on your computer. Results and limits are in `docs/accuracy.md`.

### Changed
- Built with Blood 0.0.25.

### Fixed
- The search for secrets finds many more of them: values after a name (`password: ...`, `client_secret = ...`, `"api_key": "..."`, `Şifre: ...`), phone numbers of several words and in the US format, IPv6 addresses, SendGrid keys, and addresses attached to a word (`root@10.0.0.7`, `Email:...`).
- Linux: keys are also found when Tesseract reads `_` as a space or `=` as a dash, or cuts a long key in two.

## 1.1.1 - 2026-12-28

### Added
- Color picker (`I`): shows the color under the pointer, and a click copies it as `#RRGGBB`.
- Ruler (`M`): shows the free space around the pointer up to the next edge, or the size of a dragged area, in pixels. The size goes to the clipboard.
- Copying the text of an image also reads its QR codes, in the editor, the quick menu, and the text capture shortcut. Everything happens on your computer.
- Recent Captures (`Ctrl/Cmd+Shift+H`): finds your last 50 captures again after a restart. It is off until you turn it on. Only finished images are stored, with redactions burned in, and never before the search for secrets is done.

### Changed
- The countdown before a timed capture looks and works the same on macOS, Windows, and Linux, with a Cancel button everywhere. It is one Blood window now and replaces three native ones.
- The controls of a scrolling capture are one Blood window on every platform too. They sit beside the captured area, or in the corner of the screen when there is no room.
- The message after a save is one Blood panel on every platform, at the top of the screen. A click opens the folder, on macOS and Linux too. Linux no longer sends it as a desktop notification.
- The quick menu, both as a ring and as a corner card, is one Blood panel on every platform. It has the same order, colors, and keys everywhere. Its keys work while the pointer is over it, and otherwise belong to the app you are using.
- Pinned screenshots are one Blood window on every platform. They open at their real size, move with a drag, and resize from the corner. Copy, Save, Edit, opacity, and Close appear under the pointer, the wheel changes the opacity, and a double-click opens the editor. Before, only macOS could resize them, and Windows had no Edit button.
- Text (`X`) is typed on the image, where it will stay, and no longer in a bar at the top. The cursor is ready at once, and color, size, and background change while you type. `Enter`, `Escape`, or a click beside the text places it, and so do copying, saving, and changing the tool. Before, some of these threw the text away.
- A double-click on a text edits it in place, and so does a click with the text tool.
- Closing the window for the first time says that SpatterShot keeps running in the menu bar or system tray.
- Quitting asks first when an image has drawings that you did not save or copy.

### Fixed
- **Undo keeps the automatic redactions.** Undoing a step from before the search for secrets had finished took them off the image.
- **A search for secrets that fails is no longer shown as "Clean capture".** The quick menu says "Not checked", the editor asks you to check the image yourself, and the image is not stored.
- **The search for secrets always finishes.** Closing the quick menu early, or changing to another capture, could stop it, and the image then stayed without redactions.
- **Copied text masks secrets that consist of several words,** such as card numbers with spaces, and everything that is redacted on the image. Words that you cropped away are left out.
- An image that is restored after a restart is searched for secrets again if the search had not finished.
- The quick ring leaves the keys to the app you are using when it could not open under the pointer.
- Raw captures that a crash left in the private temporary folder are deleted at the next start, as intended. The cleanup never found them before.
- Copied text leaves out words that you covered with the redaction tool. They were still in the copy before.
- Windows: a settings file without shortcuts, for example from an older version, no longer switches to the macOS shortcuts.
- Windows: an area picked with a quick drag ends where the button was released. It could be a few pixels short.
- Automatic scrolling on Windows and Linux no longer keeps the pointer inside the captured area, which made Done and Cancel hard to press.
- Windows, Linux: the editor's Ctrl shortcuts work again, such as undo, redo, duplicate, open, pin, zoom, and timed capture. Only `Ctrl+C` and `Ctrl+S` worked in 1.0.1.
- Linux: the quick menu shows up on Wayland. It opened as an invisible window before.
- Letters typed right after a click with the text tool switched tools, because the text field did not have the keyboard.
- Fast typing in a text field could lose letters.

## 1.0.1 - 2026-12-28

### Fixed
- **Linux editor:** Builds now include the GPU renderer, and the canvas shows the image. The v1.0.0 Linux packages could not open the editor window at all. CI now opens the editor and checks the screen.
- **Linux scrolling capture:** The HUD has its `Auto` / `+Snap` / `Done` / `Cancel` buttons and stays out of the captured frames. Automatic scrolling on X11 went up instead of down. It is now off on Wayland, where it never worked.
- **Linux area capture without `grim` (e.g. GNOME Wayland):** Returned the whole desktop instead of the selected area.
- **Linux window capture:** Picks a window on X11, Sway, and Hyprland instead of falling back to area selection.
- **Linux Privacy Shield:** Shielded pins stay out of SpatterShot's own captures, and the app says that other apps can still see them.

- **Windows and Linux shortcuts:** `Ctrl+C`, `Ctrl+S`, and `Ctrl+wheel` zoom did nothing in the editor. They work now.
- **Windows capture shortcuts:** Global shortcuts shown as `Ctrl+...` were registered with the Windows key, so the default `Ctrl+Shift+4` reported a conflict. They use `Ctrl` now.
- **Windows quick menu:** Its keys also reached the app behind it, so `Del` could delete a file in Explorer as well, and typing in another app could trigger Copy, Save, or Delete. The menu now takes keys only while the pointer is over it, and keeps them to itself.
- **Windows window capture:** Hidden store apps and windows on other virtual desktops are no longer picked.
- **Linux quick menu:** The radial menu takes the keyboard when it opens. The Corner Card has its buttons and opens in the corner instead of the middle of the screen.
- **Linux OCR:** Two captures in quick succession could block text recognition until a restart.

### Added
- Smooth, animated zoom that follows the pointer, from fit up to 400%, with the wheel, buttons, or keyboard.
- Explanations when you point at a toolbar, inspector, or status bar button.
- The Corner Card has the same single-key shortcuts as the radial menu (`C/S/O/E/P/Del/Esc`) and shows them on its buttons.

### Changed
- Preferences show every choice as its own button (PNG or JPG, Radial or Corner Card, closing time), with short explanations. To change a shortcut, click it and press the new keys.
- Linux Preferences list the fixed X11 shortcuts instead of offering ones that could not be set.
- Half-size (`@1x`) export uses bicubic scaling, which is closer to how the screen looks at normal resolution.
- Image scaling and JPEG export are written in Blood (`core/image_ops.blood`) and shared by all platforms, replacing three native versions. JPEGs keep full colour resolution (4:4:4). The native ABI shrinks from 85 to 80 symbols, and Linux no longer needs `libjpeg`.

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
