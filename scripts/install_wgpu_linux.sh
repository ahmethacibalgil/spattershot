#!/usr/bin/env bash
# Installs the pinned wgpu-native release that Blood's Linux UI renders with, after checking its
# SHA-256. Build-time only: SpatterShot itself never downloads anything.
set -euo pipefail

VERSION="v29.0.1.1"
case "$(uname -m)" in
  x86_64)        ARCH=x86_64;  SHA256=95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a ;;
  aarch64|arm64) ARCH=aarch64; SHA256=015fcdf1dbae82e614a783cc38017e5399ae0927a889fe9b69c9b664bc61b47a ;;
  *) echo "error: unsupported architecture $(uname -m)" >&2; exit 1 ;;
esac

# Blood only lets a downloaded package read headers from its own folder or the system
# directories, so this has to be a system-wide install (run it with sudo).
PREFIX=/usr/local

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
curl -fsSL --retry 3 --proto '=https' --tlsv1.2 \
  "https://github.com/gfx-rs/wgpu-native/releases/download/$VERSION/wgpu-linux-$ARCH-release.zip" -o "$TMP/wgpu.zip"
echo "$SHA256  $TMP/wgpu.zip" | sha256sum -c -
python3 -I -m zipfile -e "$TMP/wgpu.zip" "$TMP/out"
install -d "$PREFIX/include/webgpu" "$PREFIX/lib"
install -m 0644 "$TMP"/out/include/webgpu/*.h "$PREFIX/include/webgpu/"
# Static library only: it ends up inside the binary, so the packages need no extra dependency.
install -m 0644 "$TMP/out/lib/libwgpu_native.a" "$PREFIX/lib/"
echo "Installed wgpu-native $VERSION ($ARCH) to $PREFIX"
