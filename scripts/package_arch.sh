#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${VERSION:-1.1.0}"
BIN="${1:-$ROOT/dist/linux/spattershot}"

if [[ ! -x "$BIN" ]]; then
  echo "error: Linux binary not found at $BIN" >&2
  exit 1
fi

WORKDIR="$(mktemp -d)"
trap 'rm -rf "$WORKDIR"' EXIT

cp "$BIN" "$WORKDIR/spattershot"
cp "$ROOT/packaging/linux/spattershot.desktop" "$WORKDIR/spattershot.desktop"
cp "$ROOT/packaging/linux/spattershot.metainfo.xml" "$WORKDIR/spattershot.metainfo.xml"
cp "$ROOT/assets/AppIcon.png" "$WORKDIR/spattershot.png"
cp "$ROOT/LICENSE" "$WORKDIR/LICENSE"
sed "s/^pkgver=.*/pkgver=${VERSION}/" "$ROOT/packaging/linux/PKGBUILD" > "$WORKDIR/PKGBUILD"

# makepkg refuses to run as root; create a fresh unprivileged user if needed.
if [[ "$(id -u)" -eq 0 ]]; then
  if ! id -u spatterbuild >/dev/null 2>&1; then
    useradd -m -s /bin/bash spatterbuild
  fi
  chown -R spatterbuild:spatterbuild "$WORKDIR"
  su -s /bin/bash spatterbuild -c "cd '$WORKDIR' && makepkg -f --nodeps"
else
  (cd "$WORKDIR" && makepkg -f --nodeps)
fi

PKG_FILE="$(find "$WORKDIR" -maxdepth 1 -name 'spattershot-[0-9]*.pkg.tar.*' | head -n 1)"
if [[ -z "$PKG_FILE" ]]; then
  echo "error: makepkg produced no package" >&2
  exit 1
fi

mkdir -p "$ROOT/dist"
OUT_PKG="$ROOT/dist/$(basename "$PKG_FILE")"
cp -f "$PKG_FILE" "$OUT_PKG"
(cd "$ROOT/dist" && sha256sum "$(basename "$OUT_PKG")" > "$(basename "$OUT_PKG").sha256")
echo "==> Packaged: $OUT_PKG"
