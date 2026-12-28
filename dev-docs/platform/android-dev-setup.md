# Android development setup

The toolchain for the Android client (`openspec/changes/android-client`), installed
2026-12-19 under `~/Android` with no root and nothing system-wide. 9.8 GB in all.

| part | version | where | size |
| --- | --- | --- | --- |
| JDK | Temurin 21.0.13.1+2 (LTS) | `~/Android/jdk-21` | 346 MB |
| command-line tools | 20.0 (`cmdline-tools;20.0`) | `~/Android/sdk/cmdline-tools/latest` | 166 MB |
| platform tools (adb) | 37.0.3 | `~/Android/sdk/platform-tools` | 22 MB |
| build tools | 36.0.0 | `~/Android/sdk/build-tools/36.0.0` | 147 MB |
| platform | android-37.2 (compileSdk; current AndroidX needs 37.1 or later) | `~/Android/sdk/platforms/android-37.2` | 167 MB |
| platform | android-36 r2 (the spike's; unused now) | `~/Android/sdk/platforms/android-36` | 146 MB |
| CMake | 4.4.5 (`cmake;4.4.5`, with its ninja; the app's native build) | `~/Android/sdk/cmake/4.4.5` | 94 MB |
| Gradle | 9.9.4, run through the project's wrapper (`android/gradlew`, distribution pinned by SHA-256); the unpacked copy only made the wrapper | `~/.gradle/wrapper`, `~/Android/gradle-9.9.4` | 150 MB each |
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

## Building the app

To sign it and put it on a phone: [`android-install.md`](android-install.md).

```bash
tools/run-checks.sh android-build          # the lane: bridge tests on Linux, then Gradle
cd android && ANDROID_HOME=~/Android/sdk JAVA_HOME=~/Android/jdk-21 \
  ./gradlew assembleDebug                   # app/build/outputs/apk/debug/app-debug.apk
ANDROID_SERIAL=emulator-5594 ./gradlew connectedDebugAndroidTest   # instrumentation, emulator up
```

`android/local.properties` (not tracked) holds `sdk.dir`. Gradle builds
`libmicroide_mobile.so` for both ABIs from the root `CMakeLists.txt` with the SDK's
CMake, staging under `build/android-cxx`; OpenSSL and libssh are built there once
per ABI and variant (about a minute each). `-Pmicroide.sshJobs=N` bounds their
`make`/ninja jobs, which run outside Gradle's worker limit.

The APK's version is microide's: `versionName` is the `project(microide VERSION
X.Y.Z)` of the root `CMakeLists.txt` and `versionCode` is `X*10000 + Y*100 + Z`, so
a desktop version bump is the app's too and Android sees every release as an
upgrade. The build stops if a minor or a patch reaches 100.
`TheVersionFollowsMicroideTest` holds both.

The root `CMakeLists.txt` sets `CMAKE_CXX_SCAN_FOR_MODULES OFF` (the tree has no
C++ modules): CMake would otherwise pair the NDK's clang with the system's
`clang-scan-deps`, which fails. A cross build of a third-party CMake project also
needs `PKG_CONFIG_LIBDIR=<its prefix>/lib/pkgconfig`, or the host's pkg-config
hands it Ubuntu's OpenSSL link flags (`cmake/MobileBridge.cmake` does).

## The emulator lane

```bash
tools/run-checks.sh android-qa             # boot, instrumentation tests, then the flows
python3 tools/android/qa.py --server build/microide-mobile/microide/microide-server \
  --sshd ~/.cache/microide-qa/sshd/root/usr/sbin/sshd --serial emulator-5594   # a running emulator
```

`tools/android/qa.py` refuses to start while any emulator runs, boots `mspike33`
with its data wiped (unit `android-qa-emu`), sets the PIN `1111`, runs the
instrumentation tests, then installs the app fresh and drives it through `adb` and
`uiautomator`: hosts (add, trust, changed key, forget, re-trust), keys (make, a
shorter window that needs its own unlock, a window change behind the prompt, a check
after the window) and the connection states (connect, a drop then a host that does
not answer, back, disconnect, Disconnect during an attempt the host never answers
(within 5 s, the screen reads included), no server, a changed host key) and a host
behind a jump host (its own `authorized_keys` lines, both keys trusted in turn,
connect, Disconnect during an attempt the jump host never answers). The notes flows
put a PC on the same hub: this tree's desktop app (`--desktop`, built by the lane)
on a private display, linked to the private sshd with a key and an ssh config of
its own (`tools/android/pc_client.py`). `tools/android/two_machines.py` then has
both machines edit one note (a merge), change the same line (the phone's text in a
conflict copy, shown as kept twice), delete a note each way (the PC's delete in the
phone's Recently deleted), edit while the sshd is stopped, and sync with the app
closed (the periodic job, run through `cmd jobscheduler run`), and last lets a
reminder set on the PC ring on the phone with the app closed and snoozes it there. Each step waits, with
a bound, for what it expects on the hub, the PC and the phone. Its host is a
private sshd on a free loopback port, with its HOME under
`~/.cache/microide-android-qa` and this tree's `microide-server` installed there;
the jump host is a second one beside it (`~/.cache/microide-android-qa-jump`), the
only one that forwards. It never uses the shared loopback sshd or a running
microide server. The sshds, the server it started and the emulator
are stopped whatever happens; a failure saves a screenshot to the out directory.
`--serial` drives an emulator that is already up (no boot, no instrumentation
tests, left running): the quick loop while writing a flow. The keys flows wait out
the 1 min unlock window twice, so a run takes about 6 minutes after the boot.

## The app's permissions

| permission | used for | asked |
| --- | --- | --- |
| `INTERNET`, `ACCESS_NETWORK_STATE` | the hosts; whether a background sync is on Wi-Fi | never, granted at install |
| `RECEIVE_BOOT_COMPLETED` | the hourly sync's job and the reminders' alarm after a reboot | never, granted at install |
| `POST_NOTIFICATIONS` | a reminder's notification | when the user sets a reminder |
| `SCHEDULE_EXACT_ALARM` | a reminder on time | the app says once that it is off, with the way to the setting |

`adb shell dumpsys alarm | grep dev.pjimenez.microide` shows the one alarm; without a
reminder there is none, and `ReminderReceiver` is disabled.

## The bridge's tests on Linux

`cmake -DMICROIDE_MOBILE_BRIDGE=ON` builds `microide_mobile_tests`, which runs the
bridge against private sshds and the real `microide-server`. It needs an sshd
binary: `MICROIDE_TEST_SSHD`, else the one `tools/qa/local-sshd.sh unpack` puts
under `~/.cache/microide-qa/sshd` (unpacking only; it starts nothing). The
`android-build` lane runs them as they are; the `asan` and `tsan` lanes configure
their trees with the bridge too, so the ssh client's threads (the jump host's pump,
the stream's pump) run under both sanitizers with every other test.

## A private sshd for the emulator

The server's socket path must stay under AF_UNIX's 107 bytes, so a hand-made sshd
for the emulator keeps its HOME short (`~/.cache/mas/<name>`), listens on
`127.0.0.1` and is reached from the emulator as `10.0.2.2`. The emulator needs a
screen lock before the app can make the terminal key
(`adb shell locksettings set-pin 1111`; `locksettings clear --old 1111` after).
