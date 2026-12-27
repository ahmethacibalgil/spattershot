#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BLOOD_BIN="${BLOOD_BIN:-$(command -v blood || echo "$HOME/.local/blood/blood")}"
SKIP_TESTS="${SKIP_TESTS:-0}"

if [[ ! -x "$BLOOD_BIN" ]]; then
  echo "error: Blood compiler not found (set BLOOD_BIN or add blood to PATH)" >&2
  exit 1
fi

echo "==> Checking Blood version"
"$BLOOD_BIN" --version

echo "==> Verifying 85-symbol FFI ABI parity across macOS, Windows, and Linux"
python3 - "$ROOT" <<'PY'
import re, pathlib, sys
root = pathlib.Path(sys.argv[1])
def syms_pkg(path):
    return set(re.findall(r'"(spatter_[a-z0-9_]+)"', path.read_text(encoding='utf-8')))
s_mac = syms_pkg(root / "macos/package.blood")
s_win = syms_pkg(root / "windows/package.blood")
s_lnx = set()
for p in sorted((root / "macos").glob("linux_bridge_*.c")):
    s_lnx |= set(re.findall(r'\b(spatter_[a-z0-9_]+)\s*\(', p.read_text(encoding='utf-8')))
# Filter out internal helper names (spatter_lnx_*)
s_lnx = {s for s in s_lnx if not s.startswith("spatter_lnx_")}
assert s_mac == s_win, f"mac^win mismatch: {s_mac ^ s_win}"
assert s_mac <= s_lnx, f"missing in Linux bridge: {s_mac - s_lnx}"
print(f"Verified {len(s_mac)} shared FFI symbols across macOS, Windows, and Linux.")
PY

echo "==> Fetching verified Blood dependencies"
(cd "$ROOT" && "$BLOOD_BIN" pkg fetch)

# Workaround for Blood v0.0.23: compiler passes -fno-gnu-inline-asm, which breaks its own
# pkg/ui/linux/*.c UI_LINUX_DEP_LIB(__asm__) macro on Linux.
CC_WRAP_DIR="$(mktemp -d)"
trap 'rm -rf "$CC_WRAP_DIR"' EXIT
REAL_CC="${BLOOD_CC:-$(command -v clang)}"
cat > "$CC_WRAP_DIR/clang" <<EOF
#!/usr/bin/env bash
args=()
for a in "\$@"; do
  if [[ "\$a" == "-fno-gnu-inline-asm" ]]; then
    continue
  elif [[ "\$a" == "-std=c23" ]]; then
    args+=("-std=gnu23")
  else
    args+=("\$a")
  fi
done
exec "$REAL_CC" "\${args[@]}"
EOF
chmod +x "$CC_WRAP_DIR/clang"
ln -sf "$CC_WRAP_DIR/clang" "$CC_WRAP_DIR/cc"
export PATH="$CC_WRAP_DIR:$PATH"
export BLOOD_CC="$CC_WRAP_DIR/clang"

if [[ "$SKIP_TESTS" != "1" ]]; then
  echo "==> Running core tests"
  (cd "$ROOT/core" && "$BLOOD_BIN" test)
  echo "==> Running Linux bridge tests"
  (cd "$ROOT/macos" && "$BLOOD_BIN" test)
  echo "==> Running app tests"
  (cd "$ROOT/app" && "$BLOOD_BIN" test)
fi

echo "==> Building release Linux binary"
mkdir -p "$ROOT/dist/linux"
(cd "$ROOT/app" && "$BLOOD_BIN" build --release)

BIN_CAND=""
for c in "$ROOT/app/app" "$ROOT/target/release/spattershot" "$ROOT/target/spattershot"; do
  if [[ -x "$c" ]]; then
    BIN_CAND="$c"
    break
  fi
done
if [[ -z "$BIN_CAND" ]]; then
  BIN_CAND="$(find "$ROOT/app" "$ROOT/target" -maxdepth 3 -type f -executable \( -name app -o -name spattershot \) 2>/dev/null | head -n 1 || true)"
fi
if [[ -z "$BIN_CAND" || ! -x "$BIN_CAND" ]]; then
  echo "error: compiled Linux binary not found" >&2
  exit 1
fi

cp -f "$BIN_CAND" "$ROOT/dist/linux/spattershot"
chmod 0755 "$ROOT/dist/linux/spattershot"

echo "==> Auditing ELF DT_NEEDED for 0-Network compliance"
if command -v readelf >/dev/null 2>&1; then
  NEEDED="$(readelf -d "$ROOT/dist/linux/spattershot" | grep '(NEEDED)' || true)"
  echo "$NEEDED"
  if echo "$NEEDED" | grep -iE 'libcurl|libssl|libcrypto|libnghttp2|libsoup|libwebkit|libssh|libgnutls'; then
    echo "error: forbidden network library linked in SpatterShot binary!" >&2
    exit 1
  fi
fi

echo "==> Built: $ROOT/dist/linux/spattershot"
