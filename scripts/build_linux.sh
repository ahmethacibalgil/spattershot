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

echo "==> Verifying FFI ABI parity across macOS, Windows, and Linux"
python3 - "$ROOT" <<'PY'
import re, pathlib, sys
root = pathlib.Path(sys.argv[1])
def syms_pkg(path):
    return set(re.findall(r'"(spatter_[a-z0-9_]+)"', path.read_text(encoding='utf-8')))
want = syms_pkg(root / "native/package.blood")
# A definition starts at the beginning of a line and ends its line with an opening brace, or the whole body.
define = re.compile(r'^(?!extern|static|#|//)\w[\w \*]*?\b(spatter_[a-z0-9_]+)\s*\([^;{]*\)\s*\{', re.M)
for folder in ("mac", "win", "linux"):
    have = set()
    for p in sorted((root / "native" / folder).iterdir()):
        if p.suffix in (".m", ".c"):
            have |= set(define.findall(p.read_text(encoding='utf-8')))
    assert want <= have, f"missing in native/{folder}: {sorted(want - have)}"
print(f"Verified {len(want)} shared FFI symbols across macOS, Windows, and Linux.")
PY

echo "==> Fetching verified Blood dependencies"
(cd "$ROOT" && "$BLOOD_BIN" pkg fetch)

if [[ ! -f /usr/local/include/webgpu/wgpu.h || ! -f /usr/local/lib/libwgpu_native.a ]]; then
  echo "error: wgpu-native v29 is missing; run: sudo ./scripts/install_wgpu_linux.sh" >&2
  exit 1
fi

# UI_LINUX_HAS_WGPU=1 (set in the wrapper below) turns missing headers into a build error.
# Without it Blood silently builds a binary that cannot open a window.
# Workaround, needed since Blood v0.0.23: the compiler passes -fno-gnu-inline-asm, which breaks its own
# pkg/ui/linux/*.c UI_LINUX_DEP_LIB(__asm__) macro on Linux.
CC_WRAP_DIR="$(mktemp -d)"
trap 'rm -rf "$CC_WRAP_DIR"' EXIT
# Blood's renderer source uses C23 #embed, which needs clang 19 or newer.
REAL_CC="${BLOOD_CC:-}"
if [[ -z "$REAL_CC" ]]; then
  for c in clang clang-22 clang-21 clang-20 clang-19; do
    if command -v "$c" >/dev/null && [[ "$("$c" -dumpversion | cut -d. -f1)" -ge 19 ]]; then
      REAL_CC="$(command -v "$c")"
      break
    fi
  done
fi
if [[ -z "$REAL_CC" ]]; then
  echo "error: clang 19 or newer is required (Ubuntu 24.04: apt install clang-19 lld-19)" >&2
  exit 1
fi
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
exec "$REAL_CC" -Wno-unused-command-line-argument -DUI_LINUX_HAS_WGPU=1 -L/usr/local/lib "\${args[@]}"
EOF
chmod +x "$CC_WRAP_DIR/clang"
ln -sf "$CC_WRAP_DIR/clang" "$CC_WRAP_DIR/cc"
export PATH="$CC_WRAP_DIR:$PATH"
export BLOOD_CC="$CC_WRAP_DIR/clang"

if [[ "$SKIP_TESTS" != "1" ]]; then
  echo "==> Running core tests"
  (cd "$ROOT/core" && "$BLOOD_BIN" test)
  echo "==> Running Linux bridge tests"
  (cd "$ROOT/native" && "$BLOOD_BIN" test)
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

echo "==> Checking that the GPU renderer is linked in"
if grep -aq "built without the wgpu-native" "$ROOT/dist/linux/spattershot"; then
  echo "error: the binary has no renderer and could not open its editor window" >&2
  exit 1
fi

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
