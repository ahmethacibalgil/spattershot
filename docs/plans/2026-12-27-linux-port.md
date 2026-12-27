<!-- plan-depth: full -->
# SpatterShot Linux Port Plan (Wayland + X11, .deb, .rpm, Arch)

## Goal / Amaç
SpatterShot'ı Linux masaüstü için tam kullanılabilir hale getir (Wayland + X11 fallback, yerel OCR, clipboard, image decode/JPEG/text, system tray, overlay, pinned windows, single-instance, autostart). Ardından `.deb`, `.rpm` ve Arch (`PKGBUILD`) paketlerini Docker'da derleyip doğrula ve GitHub CI/Release'e hazır hale getir. 0-Network garantisi korunur.

## Inventory / Envanter
- **Blood toolchain:** `anomalyco/blood` `v0.0.23` (`blood-0.0.23-linux-x86_64.tar.gz`, `blood-0.0.23-linux-arm64.tar.gz`).
- **Mevcut stub:** `macos/linux_bridge_stubs.c` (282 satır, 85 `spatter_*` sembolü, sadece `sleep_ms` ve `format_local_timestamp` çalışıyor).
- **Platform branch'leri (`std.os.target()`):**
  - `app/settings_io.blood` (satır 34, 38, 54, 62, 82, 224, 252, 268, 356): `run_screencapture*` şu an Windows değilse `/usr/sbin/screencapture` çalıştırıyor.
  - `app/main.blood` (186, 288, 419), `app/actions.blood` (773, 1179, 1257, 1263), `app/view_popovers.blood` (377, 510), `app/bench.blood` (11), `app/editor_view.blood` (7).
  - `macos/bridge_tests.blood` (81, 147, 212).
- **Blood `ui` Linux backend (`v0.0.23`):** `linux/*.c` (Wayland/X11 + opsiyonel `wgpu_native` + `harfbuzz`, `fontconfig`, `freetype`, `xkbcommon`, `xcb`, `xcb-randr`, `dbus-1`).
- **CI (`.github/workflows/ci.yml`):** `verify-linux-stubs` sadece stub compile + sembol parity yapıyor.
- **Paketleme:** `packaging/linux/` henüz yok.

## Coverage / Kapsam
| Boyut | Karar |
|---|---|
| 85-sembol FFI ABI parity | in scope (macOS/Windows/Linux tam eşleşme) |
| Wayland + X11 ekran yakalama | in scope (`org.freedesktop.portal.Screenshot` via D-Bus + `grim`/`slurp` + X11 `XGetImage`/overlay) |
| Yerel OCR (sync + async) | in scope (`tesseract` TSV çıktı, `eng+tur` -> `eng` fallback, Apple Vision bottom-left koordinat normalizasyonu) |
| Image decode / resampler / JPEG / text | in scope (`gdk-pixbuf` veya `libpng`+`libjpeg`+pure C resampler + Cairo/Pango UTF-8/Türkçe metin çizimi) |
| Clipboard (PNG + UTF-8 + transient) | in scope (`wl-copy`/`wl-paste` + `xclip` fallback) |
| System tray + HUD toast | in scope (D-Bus StatusNotifierItem / `libdbus-1` + `org.freedesktop.Notifications`) |
| Quick Access Overlay & Pins (max 8) | in scope (non-blocking pipe `EV_OVERLAY_WAKE = 42`) |
| Single-instance + XDG autostart + File picker | in scope (`flock`, `~/.config/autostart/spattershot.desktop`, Portal FileChooser / `zenity`/`kdialog`) |
| 0-Network garantisi | in scope (`caps` değişmez; `readelf -d` ile `libcurl`, `libssl`, `libcrypto`, `libnghttp2`, `libsoup`, `libwebkit` yasak) |
| Paketler: `.deb`, `.rpm`, Arch | in scope (`packaging/linux/`, `scripts/build_linux.sh`, `package_{deb,rpm,arch}.sh`) |
| CI & Release docs | in scope (`.github/workflows/ci.yml`, `README.md`, `CHANGELOG.md`) |

## Risks / Riskler
1. **Wayland compositor farklılıkları:** GNOME/KDE `org.freedesktop.portal.Screenshot` kullanır (kullanıcı onayı ister, scrolling capture'da sessiz rect yakalama kısıtlı olabilir); wlroots (Sway/Hyprland) `grim`/`slurp` ile anlık sessiz yakalama destekler.
2. **Blood `v0.0.23` Linux `ui` backend:** İlk adımda Docker'da `blood pkg fetch && blood build` denenip `wgpu_native` ve sistem kütüphane gereksinimleri doğrulanmalı.
3. **Mimari farkı:** Yerel Mac `arm64`; Docker `linux/arm64` native çalışır. `x86_64` `.deb`/`.rpm`/Arch paketleri GitHub Actions `ubuntu-24.04` / Fedora / Arch runner'larında derlenir.
4. **Harici runtime araçlar:** `tesseract-ocr`, `wl-clipboard`, `xclip`, `grim`, `slurp`, `xdg-desktop-portal` paket bağımlılığı (`Depends` / `Recommends`) olarak doğru tanımlanmalı.

## Non-goals / Kapsam dışı
- Flatpak / Snap / AppImage bu turda kapsam dışı (istek: `.deb`, `.rpm`, Arch).
- AUR'a otomatik yayın / PPA / COPR hesap kurulumu (kullanıcı hesabı/anahtarı gerekir).
- macOS/Windows backend kodlarında davranış değişikliği.

## Tasks / Görevler
1. **Docker Toolchain Probe (`ubuntu:24.04`):** `blood-0.0.23-linux-arm64.tar.gz` ile `core` ve `app` test/derleme doğrulaması; eksik `ui` kütüphane gereksinimlerini netleştir.
2. **Modular Linux Bridge (`macos/linux_bridge_*.c`):**
   - `linux_bridge_internal.h` (runtime Wayland/X11 detection, güvenli `fork`/`execvp` argv helper, `0700` temp dir, pipe helper)
   - `linux_bridge_ocr.c` (sync+async `tesseract` TSV -> JSON, bottom-left origin)
   - `linux_bridge_image.c` (decode, Lanczos/bilinear resampler, metadata-free JPEG, Cairo/Pango text)
   - `linux_bridge_capture.c` (Wayland portal + `grim`/`slurp` + X11 `XGetImage` + interactive picker + countdown + scroll HUD)
   - `linux_bridge_tray.c` (SNI tray, clipboard `wl-copy`/`xclip`, single-instance `flock`, XDG autostart, notifications, file picker)
   - `linux_bridge_overlay.c` & `linux_bridge_pins.c` (QA radial/card, floating pins)
3. **Blood Paket & Hedef Düzeltmeleri:**
   - `macos/package.blood`: `linux: Link` kaynaklarını ve opsiyonel kütüphaneleri güncelle.
   - `app/settings_io.blood` (ve gerekirse `app/main.blood`, `app/actions.blood`, `app/view_popovers.blood`, `macos/bridge_tests.blood`): Linux'u native capture yoluna bağla.
4. **Masaüstü Entegrasyonu & Build/Audit Script:**
   - `packaging/linux/spattershot.desktop`, `spattershot.metainfo.xml`, `spattershot.spec`, `PKGBUILD`.
   - `scripts/build_linux.sh` (`blood test`, `blood build`, `readelf -d` 0-Network audit).
   - `scripts/package_deb.sh`, `scripts/package_rpm.sh`, `scripts/package_arch.sh`.
5. **Docker Doğrulama:**
   - `ubuntu:24.04`: build + test + `.deb` oluştur + `dpkg -i` / `dpkg -c` / `ldd` + `xvfb-run` smoke test.
   - `fedora:41`: `.rpm` oluştur + `rpm -qlp` / kurulum kontrolü.
   - `archlinux:latest`: `PKGBUILD` ile `makepkg` doğrulaması.
6. **GitHub CI & Dokümantasyon:**
   - `.github/workflows/ci.yml`: Linux build, test, `.deb`, `.rpm`, Arch artifact job'ları.
   - `README.md` & `CHANGELOG.md`: Linux kurulum ve platform durumu güncellemesi.

## Rollout / Yayına alma
- Tüm Docker testleri ve CI yeşil olduktan sonra git tag/release'e `.deb`, `.rpm`, `.pkg.tar.zst` (+ `.sha256`) eklenir. Push/release öncesi kullanıcı onayı alınır.

## Open questions / Açık sorular
1. **GTK3 vs saf X11/Wayland overlay:** Quick Access Radial/Card, Pins, Countdown ve Region Picker için `gtk3` (+ `gtk-layer-shell` Wayland desteği için) bağımlılığı uygun mu? (Önerilen: evet, Wayland + X11 ikisinde de tek temiz kodla çalışır ve her Linux masaüstünde kurulu.)
2. **İmaj/Metin kütüphaneleri:** `libpng` + `libjpeg` + `cairo` + `pango` + `gdk-pixbuf-2.0` bağımlılığı uygun mu? (Önerilen: evet, 0-Network ve tüm distro'larda standart.)
3. **OCR:** `tesseract-ocr` opsiyonel/önerilen bağımlılık olarak (`eng` + `tur`) uygun mu? (Önerilen: evet.)
4. **Release hedefi:** Onaylarsan commit edip yeni patch/minor release veya `v1.0.0` güncellemesi mi istersin?
