#!/usr/bin/env bash
# Runs a command on a private Xvfb display. The server picks its own free display
# number (-displayfd), so it cannot race the soak's or another lane's X servers
# for one the way `xvfb-run -a` does: that checks the lock files and then starts,
# and a server started in between leaves it failing. Exits 77 (ctest's
# SKIP_RETURN_CODE) when Xvfb is not installed.
set -euo pipefail

if ! command -v Xvfb >/dev/null 2>&1; then
  echo "skipped: no Xvfb"
  exit 77
fi

work="$(mktemp -d)"
Xvfb -displayfd 3 -screen 0 1024x768x24 -nolisten tcp 3>"$work/display" 2>"$work/xvfb.log" &
server=$!
trap 'kill "$server" 2>/dev/null || true; wait "$server" 2>/dev/null || true; rm -rf "$work"' EXIT

for _ in $(seq 200); do
  [[ -s "$work/display" ]] && break
  if ! kill -0 "$server" 2>/dev/null; then
    echo "Xvfb exited before it chose a display:" >&2
    cat "$work/xvfb.log" >&2
    exit 1
  fi
  sleep 0.05
done
display="$(head -n1 "$work/display")"
if [[ -z "$display" ]]; then
  echo "Xvfb chose no display within 10 s:" >&2
  cat "$work/xvfb.log" >&2
  exit 1
fi

env -u WAYLAND_DISPLAY DISPLAY=":$display" SDL_VIDEO_DRIVER=x11 "$@"
