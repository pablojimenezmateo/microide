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

# The display number arrives on a FIFO, so the wait is for Xvfb itself: the read
# returns when it has chosen a display, or fails when it exits and the write end
# closes. A poll with a deadline (10 s until 2026-12-21) failed the TSan lane on a
# loaded CI runner with the server alive and nothing wrong; ctest's own timeout
# bounds a server that hangs.
work="$(mktemp -d)"
mkfifo "$work/display"
Xvfb -displayfd 3 -screen 0 1024x768x24 -nolisten tcp 3>"$work/display" 2>"$work/xvfb.log" &
server=$!
trap 'kill "$server" 2>/dev/null || true; wait "$server" 2>/dev/null || true; rm -rf "$work"' EXIT

display=""
if ! IFS= read -r display <"$work/display" || [[ -z "$display" ]]; then
  echo "Xvfb exited before it chose a display:" >&2
  cat "$work/xvfb.log" >&2
  exit 1
fi

# Xvfb has no GPU, so Vulkan here is the software driver when it is installed. A
# hardware driver that offers itself on this display anyway is not what the run
# is about: NVIDIA 595.112 did (2026-12-25) and crashed the TSan build of the
# Vulkan probe in a thread of its own that the sanitizer never saw start.
software_vulkan=/usr/share/vulkan/icd.d/lvp_icd.json
vulkan=()
if [[ -z "${VK_DRIVER_FILES:-}" && -r "$software_vulkan" ]]; then
  vulkan=(VK_DRIVER_FILES="$software_vulkan")
fi

env -u WAYLAND_DISPLAY DISPLAY=":$display" SDL_VIDEO_DRIVER=x11 "${vulkan[@]}" "$@"
