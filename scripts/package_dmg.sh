#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIST_DIR="$ROOT_DIR/dist"
APP_BUNDLE="$DIST_DIR/SpatterShot.app"
VERSION="1.1.3"
ARCH="$(uname -m)"
DMG_NAME="SpatterShot-${VERSION}-${ARCH}.dmg"
DMG_PATH="$DIST_DIR/$DMG_NAME"
SHA_PATH="$DIST_DIR/${DMG_NAME}.sha256"

if [[ ! -d "$APP_BUNDLE" ]]; then
  "$ROOT_DIR/scripts/bundle_macos.sh"
fi

STAGE_DIR="$(mktemp -d "${TMPDIR:-/tmp}/spattershot_dmg.XXXXXX")"
trap 'rm -rf "$STAGE_DIR"' EXIT

echo "==> Preparing DMG staging directory..."
cp -R "$APP_BUNDLE" "$STAGE_DIR/SpatterShot.app"
ln -s /Applications "$STAGE_DIR/Applications"

rm -f "$DMG_PATH" "$SHA_PATH"
echo "==> Building $DMG_PATH..."
hdiutil create \
  -volname "SpatterShot $VERSION" \
  -srcfolder "$STAGE_DIR" \
  -ov \
  -format UDZO \
  "$DMG_PATH"

echo "==> Writing SHA256 checksum..."
(cd "$DIST_DIR" && shasum -a 256 "$DMG_NAME" > "${DMG_NAME}.sha256")

echo "==> Verifying DMG..."
hdiutil verify "$DMG_PATH"
ls -lh "$DMG_PATH" "$SHA_PATH"
cat "$SHA_PATH"
