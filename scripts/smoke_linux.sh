#!/usr/bin/env bash
# Opens a solid magenta image in the real editor and checks that it reaches the screen.
# Run under X11 with a Vulkan driver, for example:
#   xvfb-run -a -s "-screen 0 1280x800x24" ./scripts/smoke_linux.sh
# Needs ImageMagick and xdotool; mesa-vulkan-drivers is enough on machines without a GPU.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="${1:-$ROOT/dist/linux/spattershot}"
TMP="$(mktemp -d)"
APP_PID=""
trap '[[ -n "$APP_PID" ]] && kill "$APP_PID" 2>/dev/null; rm -rf "$TMP"' EXIT

convert -size 900x500 xc:'#ff00ff' "$TMP/in.png"
"$BIN" "$TMP/in.png" >"$TMP/app.log" 2>&1 &
APP_PID=$!

for _ in $(seq 1 30); do
  sleep 1
  kill -0 "$APP_PID" 2>/dev/null || break
  import -window root "$TMP/screen.png"
  SHARE="$(convert "$TMP/screen.png" -fill black +opaque '#ff00ff' -fill white -opaque '#ff00ff' -colorspace Gray -format '%[fx:int(mean*100)]' info:)"
  if [[ "$SHARE" -ge 10 ]]; then
    echo "Editor shows the image (${SHARE}% of the screen)."
    exit 0
  fi
done
echo "error: the editor never showed the image" >&2
cat "$TMP/app.log" >&2
exit 1
