# Linux Build

The supported Linux bring-up path is a recent Ubuntu/Debian. SDL3 and SDL3_ttf
are not taken from the system: the configure step downloads pinned, hash-checked
releases, applies `cmake/patches` (SDL bugs microide hits, such as
[the Vulkan constant-buffer overrun](sdl-vulkan-constant-buffer-overrun.md)) and
links them statically (`microide_add_sdl` in `CMakeLists.txt`).

## Nix (flakes)

If you have Nix with flakes enabled, the repo `flake.nix` builds microide with no
manual dependency install — it is the canonical, reproducible dependency set:

```bash
nix build              # optimized (LTO) binary -> ./result/bin/microide
nix run                # build and launch
nix develop            # toolchain + libs shell (cmake/ninja/lld + SDL3/PCRE2/Lua)
nix flake check        # build microide_tests and run ctest headless
```

`nix develop` gives the same compilers and libraries the package uses, so the
`cmake … && cmake --build …` inner loop works inside it; configure with
`-DFETCHCONTENT_TRY_FIND_PACKAGE_MODE=ALWAYS` there, so CMake takes the shell's
patched SDL3 instead of building its own. On non-NixOS hosts, GPU
GL may need a wrapper such as `nixGL` to launch the GUI (a general SDL/OpenGL
caveat, not specific to microide).

The packaged binary is wrapped (`postFixup` in `flake.nix`) to set `XCURSOR_PATH`.
microide draws every mouse cursor with the host's X cursor theme
(`SDL_CreateSystemCursor`), and the Nix-built `libXcursor` only searches the Nix
store by default, so on a non-NixOS host an unwrapped binary falls back to tiny
monochrome core cursors. The wrapper points the search path at the standard host
locations (`/usr/share/icons`, `~/.icons`, …) so the desktop's theme is
discoverable; any `XCURSOR_PATH` the user already exports still wins. The wrapper
deliberately does **not** set `XCURSOR_SIZE`: on X11 `libXcursor` reads the
desktop-configured size from the X resource database (`Xcursor.size`), and an
`XCURSOR_SIZE` env var would override it — pinning a fixed size that ignores the
desktop and HiDPI scaling. Leaving it unset lets X11 honor xrdb/DPI and Wayland
honor the output scale. Nothing in `src/` is Nix-specific — the apt/`.deb` build
links the system `libXcursor`, which already searches `/usr/share/icons`.

## Debian/Ubuntu

```bash
sudo apt-get install -y cmake ninja-build pkg-config patch \
  libpcre2-dev liblua5.4-dev libfontconfig-dev libfreetype-dev libharfbuzz-dev \
  libx11-dev libxext-dev libxcursor-dev libxi-dev libxfixes-dev libxrandr-dev \
  libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev libegl-dev \
  libdbus-1-dev libibus-1.0-dev libdecor-0-dev libudev-dev
cmake -S . -B build -G Ninja
cmake --build build --target microide microide_tests -j8
```

The X11, Wayland, EGL and input-method headers are what SDL builds its backends
from; it loads each of those libraries at run time. Add
`-DMICROIDE_ENABLE_LUA_PLUGINS=OFF` to the configure step for a minimal build
without the Lua plugin runtime.

A sandboxed build with no network takes SDL3 and SDL3_ttf from `find_package`
instead: pass `-DFETCHCONTENT_TRY_FIND_PACKAGE_MODE=ALWAYS` and provide them with
the same patches applied, as the Nix flake does.

## Debian package

To build a local `.deb` from this repository:

```bash
./scripts/package-deb.sh
```

To install the most recently built package:

```bash
sudo ./scripts/install-deb.sh
```

The package installs the binary to `/usr/bin/microide` and runtime assets to
`/usr/share/microide/assets`.

## Fonts

If `SDL3_ttf` is available at configure time, `microide` looks for
`assets/fonts/JetBrainsMono-Regular.ttf` (copied to `build/microide/assets/` by
CMake's `microide_runtime_assets`, which `microide`, `microide_tests` and
`microide_perf` depend on, so each binary reads the assets beside it), then common system font locations, and finally falls back to the SDL
debug-text backend if neither is found.

## Test

```bash
ctest --test-dir build --output-on-failure
```

See `dev-docs/platform/host-platform-bringup.md` for the focused host-facing regression slice,
and the sanitizer / fuzz workflows in `CLAUDE.md` for risky changes.
