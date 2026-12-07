#!/usr/bin/env bash
# Installs what CMake needs to build SDL3 and SDL3_ttf: microide builds both
# itself, from pinned upstream releases with its patches applied
# (CMakeLists.txt, microide_add_sdl; cmake/patches).
#
# SDL 3.4 refuses to configure an X11 backend without XDBE, XSHAPE and XSYNC
# (libxext-dev). The rest are the X11 extensions, Wayland, EGL and input-method
# headers the system SDL it replaced was built with; SDL loads each library at
# run time, so none of them becomes a dependency of the package.

set -euo pipefail

sudo apt-get -o Acquire::Retries=5 install -y --no-install-recommends \
  libx11-dev libxext-dev libxcursor-dev libxi-dev libxfixes-dev libxrandr-dev \
  libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev libegl-dev \
  libdbus-1-dev libibus-1.0-dev libdecor-0-dev libudev-dev
