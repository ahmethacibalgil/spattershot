#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${VERSION:-1.0.0}"
BIN="${1:-$ROOT/dist/linux/spattershot}"

if [[ ! -x "$BIN" ]]; then
  echo "error: Linux binary not found at $BIN" >&2
  exit 1
fi

TOPDIR="$(mktemp -d)"
trap 'rm -rf "$TOPDIR"' EXIT
mkdir -p "$TOPDIR"/{BUILD,RPMS,SOURCES,SPECS,SRPMS}

cp "$BIN" "$TOPDIR/SOURCES/spattershot"
cp "$ROOT/packaging/linux/spattershot.desktop" "$TOPDIR/SOURCES/spattershot.desktop"
cp "$ROOT/packaging/linux/spattershot.metainfo.xml" "$TOPDIR/SOURCES/spattershot.metainfo.xml"
cp "$ROOT/assets/AppIcon.png" "$TOPDIR/SOURCES/spattershot.png"
cp "$ROOT/LICENSE" "$TOPDIR/SOURCES/LICENSE"
cp "$ROOT/packaging/linux/spattershot.spec" "$TOPDIR/SPECS/spattershot.spec"

# Blood's ui package embeds -Wl,-rpath,/usr/local/lib; allow rpmbuild check-rpaths.
QA_RPATHS=0x0002 rpmbuild -bb \
  --define "_topdir $TOPDIR" \
  --define "_spatter_version $VERSION" \
  "$TOPDIR/SPECS/spattershot.spec"

RPM_FILE="$(find "$TOPDIR/RPMS" -name '*.rpm' | head -n 1)"
if [[ -z "$RPM_FILE" ]]; then
  echo "error: rpmbuild produced no rpm" >&2
  exit 1
fi

mkdir -p "$ROOT/dist"
OUT_RPM="$ROOT/dist/$(basename "$RPM_FILE")"
cp -f "$RPM_FILE" "$OUT_RPM"
(cd "$ROOT/dist" && sha256sum "$(basename "$OUT_RPM")" > "$(basename "$OUT_RPM").sha256")
echo "==> Packaged: $OUT_RPM"
