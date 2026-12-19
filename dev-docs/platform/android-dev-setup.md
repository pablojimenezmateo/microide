# Android development setup

The toolchain for the Android client (`openspec/changes/android-client`), installed
2026-12-19 under `~/Android` with no root and nothing system-wide. 9.8 GB in all.

| part | version | where | size |
| --- | --- | --- | --- |
| JDK | Temurin 21.0.13.1+2 (LTS) | `~/Android/jdk-21` | 346 MB |
| command-line tools | 20.0 (`cmdline-tools;20.0`) | `~/Android/sdk/cmdline-tools/latest` | 166 MB |
| platform tools (adb) | 37.0.3 | `~/Android/sdk/platform-tools` | 22 MB |
| build tools | 36.0.0 | `~/Android/sdk/build-tools/36.0.0` | 147 MB |
| platform | android-36 r2 (compileSdk) | `~/Android/sdk/platforms/android-36` | 146 MB |
| NDK | r29 (29.0.14206865) | `~/Android/sdk/ndk/29.0.14206865` | 2.4 GB |
| emulator | 37.3.10 | `~/Android/sdk/emulator` | 853 MB |
| system image | `system-images;android-33;default;x86_64` r2 (AOSP, minSdk) | `~/Android/sdk/system-images` | 4.2 GB |
| AVD `mspike33` | pixel_6 profile, 3 GB RAM, 4 cores | `~/Android/avd` | 1.1 GB |
| downloads kept | archives and verified sources | `~/Android/downloads` | 580 MB |

The JDK archive was checked against Adoptium's SHA-256, the command-line tools
against the SHA-1 in Google's repository manifest; `sdkmanager` checks the rest.

## Command-line tools 20.0, not 24.0

`cmdline-tools` 24.0 replaces `sdkmanager` with a wrapper around the "Android CLI",
which installs itself under `~/.android/cli` and spools usage metrics (the command
line, with paths redacted, and the names of environment variables such as
`CLAUDECODE`) for upload. One `--version` and one `--list` ran before this was
noticed; the wrapper, its spool and `~/.android/bin` were deleted and 20.0, the last
plain Java `sdkmanager`, installed instead. `~/.android/analytics.settings` records
`hasOptedIn: false`. Do not upgrade the command-line tools past 20.0 without checking
that again.

## Environment

```bash
export JAVA_HOME=~/Android/jdk-21 ANDROID_SDK_ROOT=~/Android/sdk ANDROID_AVD_HOME=~/Android/avd
S=~/Android/sdk/cmdline-tools/latest/bin/sdkmanager   # S --list_installed
```

## The emulator

Headless on KVM, started outside the terminal's process tree:

```bash
systemd-run --user --quiet --collect --unit=mspike-emu -p WorkingDirectory=$HOME/Android \
  --setenv=ANDROID_SDK_ROOT=$HOME/Android/sdk --setenv=ANDROID_AVD_HOME=$HOME/Android/avd \
  --setenv=ANDROID_EMULATOR_HOME=$HOME/.android --setenv=PATH=$PATH \
  $HOME/Android/sdk/emulator/emulator -avd mspike33 -no-window -no-audio -no-boot-anim \
  -no-snapshot-save -gpu swiftshader_indirect -no-metrics -port 5594 -memory 3072 -cores 4
~/Android/sdk/platform-tools/adb -s emulator-5594 shell getprop sys.boot_completed
systemctl --user stop mspike-emu
```

A cold boot takes about 45 s. The emulator starts its own adb server on port 5037.
It reaches this machine's loopback at `10.0.2.2`; `127.0.0.2` and other loopback
addresses are not reachable from it, which is what makes a jump-host test honest.

The x86_64 image runs x86_64 code only: arm64-v8a builds are compiled and linked
here but not run.

## Cross-compiling the kernel

```bash
NDK=~/Android/sdk/ndk/29.0.14206865
cmake -S . -B build/android-x86_64 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=x86_64 -DANDROID_PLATFORM=android-33 \
  -DMICROIDE_SERVER_ONLY=ON -DCMAKE_CXX_SCAN_FOR_MODULES=OFF -DMICROIDE_USE_CCACHE=OFF
cmake --build build/android-x86_64 --target microide_kernel_link_probe
```

`CMAKE_CXX_SCAN_FOR_MODULES=OFF` for the reason the clang lane sets it: Ninja
otherwise pairs the NDK's clang with the system's `clang-scan-deps`, which fails.
A cross build of a third-party CMake project also needs
`PKG_CONFIG_LIBDIR=<its prefix>/lib/pkgconfig`, or the host's pkg-config hands it
Ubuntu's OpenSSL link flags.
