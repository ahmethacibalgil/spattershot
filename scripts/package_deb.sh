#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${VERSION:-1.0.0}"
BIN="${1:-$ROOT/dist/linux/spattershot}"

if [[ ! -x "$BIN" ]]; then
  echo "error: Linux binary not found at $BIN" >&2
  exit 1
fi

ARCH_UNAME="$(uname -m)"
case "$ARCH_UNAME" in
  x86_64|amd64) DEB_ARCH="amd64" ;;
  aarch64|arm64) DEB_ARCH="arm64" ;;
  *) echo "error: unsupported arch $ARCH_UNAME" >&2; exit 1 ;;
esac

STAGE="$ROOT/dist/deb-stage"
OUT_DEB="$ROOT/dist/spattershot_${VERSION}_${DEB_ARCH}.deb"
rm -rf "$STAGE"
mkdir -p \
  "$STAGE/DEBIAN" \
  "$STAGE/usr/bin" \
  "$STAGE/usr/share/applications" \
  "$STAGE/usr/share/metainfo" \
  "$STAGE/usr/share/icons/hicolor/512x512/apps" \
  "$STAGE/usr/share/doc/spattershot"

install -m 0755 "$BIN" "$STAGE/usr/bin/spattershot"
install -m 0644 "$ROOT/packaging/linux/spattershot.desktop" "$STAGE/usr/share/applications/spattershot.desktop"
install -m 0644 "$ROOT/packaging/linux/spattershot.metainfo.xml" "$STAGE/usr/share/metainfo/spattershot.metainfo.xml"
install -m 0644 "$ROOT/assets/AppIcon.png" "$STAGE/usr/share/icons/hicolor/512x512/apps/spattershot.png"
install -m 0644 "$ROOT/LICENSE" "$STAGE/usr/share/doc/spattershot/copyright"

cat > "$STAGE/DEBIAN/control" <<EOF
Package: spattershot
Version: ${VERSION}
Section: graphics
Priority: optional
Architecture: ${DEB_ARCH}
Maintainer: Ahmet Faruk Hacibalgil <ahmethacibalgil@users.noreply.github.com>
Depends: libgtk-3-0t64 | libgtk-3-0, libgdk-pixbuf-2.0-0, libpango-1.0-0, libpangocairo-1.0-0, libcairo2, libdbus-1-3, libpng16-16t64 | libpng16-16, libjpeg-turbo8 | libjpeg62-turbo
Recommends: tesseract-ocr, tesseract-ocr-eng, tesseract-ocr-tur, wl-clipboard, xclip, grim, slurp, xdg-desktop-portal, libgtk-layer-shell0, xdotool
Homepage: https://github.com/ahmethacibalgil/spattershot
Description: 0-Network GPU auto-redact screenshot studio
 Captures screen areas, windows, full displays, and scrolling views,
 detects sensitive data 100% locally with Tesseract OCR, and renders
 GPU annotations with zero network access and metadata-free exports.
EOF

mkdir -p "$ROOT/dist"
dpkg-deb --build --root-owner-group "$STAGE" "$OUT_DEB"
(cd "$ROOT/dist" && sha256sum "$(basename "$OUT_DEB")" > "$(basename "$OUT_DEB").sha256")
rm -rf "$STAGE"
echo "==> Packaged: $OUT_DEB"
