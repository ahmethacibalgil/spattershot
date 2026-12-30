# Changelog

## 1.1.4 - 2026-12-30

### Added
- `spattershot --accuracy` also measures long and very large images. The numbers from before and after the fix below are in `docs/accuracy.md`.

### Fixed
- macOS: text is now read, and secrets in it are looked for, in long and very large images, such as scrolling captures and 5K screens, and on screens full of similar lines, such as log files. Before, text recognition often returned nothing or only a part, and the app still said "Clean capture" or "no secrets detected", or covered only some of the secrets. Check images of this kind that you shared from an earlier version, even if some secrets in them were covered. Text recognition can still misread or skip a line, so look at such images yourself before you share them. Looking for secrets in a very long image can take a few seconds.
- Linux: the search for secrets and copying the text of an image work when the system writes decimals with a comma, as in Turkish or German. Before, the search found no secrets on these systems and still said "no secrets detected". Check images that you shared from such a system.
- Linux and Windows: a secret is no longer cut in two where two parts of a large image meet. Before, the app read a large image in parts that hardly overlapped, so a secret at such a place could be read as two halves and stay uncovered, and the app could still say "Clean capture" or "no secrets detected", or cover only the other secrets. On Linux this concerns images wider than 3200 pixels with a side longer than 4096 pixels, such as 5K screens and long scrolling captures of a 4K screen. On Windows the limit depends on the system, and full captures of a 4K screen can be affected too. Check images of this kind that you shared from an earlier version, even if some secrets in them were covered. Text recognition can still misread or skip a line, and on Windows a very long key can still be cut, so look at such images yourself before you share them. The fix was tested on Linux, but not yet on Windows.
- When the result of the search for secrets cannot be read, the app warns you to check the image before you share it. Before, it said "no secrets detected".
- Copying the text of an image says when the text could not be read. Before, it said that there is no text in the image.
- Pixelate and Blur no longer carry anything from the area they cover. Before, a short code could be worked out from the result. They now draw a neutral gray pattern, so the covered area no longer takes the colors of the picture. If you shared a picture with a pixelated or blurred secret from an earlier version, treat that secret as exposed and replace it.
- The editor no longer shows an old preview with uncovered secrets when a scan finishes while its window is hidden, or when a menu, a shortcut, or a capture interrupts moving a redaction. Copied and saved images were not affected.
- More access tokens are found and covered: GitHub refresh, Slack app, Groq, xAI, DigitalOcean, Shopify, Google OAuth, PyPI, Docker Hub, HashiCorp Vault, Notion, Linear, Stripe restricted test, Supabase secret, GitLab runner, and Telegram bot tokens.
- One damaged value in the settings file no longer resets all your settings. SpatterShot keeps a copy of the damaged file, tells you about it, and ignores shortcuts that have no modifier key, except F1-F12 and PrintScreen.
- Deleting a capture from the quick menu while a text was being edited no longer hides or removes a redaction in the previous capture. Before, a saved or copied image of that capture could miss the redaction.
- Keys, JWTs, and tokens that wrap over several lines are now looked for on every line, not only the first. A short piece at the end can still be missed, so check wrapped secrets yourself before you share.
- Tokens that text recognition splits with a space or reads with one wrong character are now covered in most cases. Before, the second part often stayed visible. In copied text, a path or address right after a long token can now be hidden too.
- An image that was not checked for secrets is no longer called clean. Before, the app could say "Clean capture" or "Copied clean" when "Hide Secrets Right After Capture" was off, or when the search for secrets had failed. The quick menu now shows "Not checked", and copying, saving, or pinning such an image tells you to look at it before sharing. Check images that you shared from an earlier version in one of these cases.
- An image is no longer called clean after you delete, turn off, or move a redaction away from a secret.
- A failed copy or save is always reported, and the quick menu stays open. "Saved & copied" appears only when both worked.
- The status bar no longer keeps the message of the previous capture when you switch to another one.
- Recent Captures keeps only images that were checked for secrets. It says so when "Hide Secrets Right After Capture" is off, and an image opened from it is checked again when that setting is on.
- Linux: looking for secrets and reading text are several times faster on screens full of text. In a test on two processor cores, one such image took about 4 seconds instead of 10. The text that is read is the same.

### Known limits
- When you turn on another kind of secret under "Secrets to Find", only the open image is searched again. Look again at older captures and pinned images before you share them.
- macOS: while the computer is very busy, text recognition can come back without any text. Look at the image yourself before you share it.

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
