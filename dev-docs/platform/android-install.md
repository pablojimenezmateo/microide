# Installing the Android app on your phone

You build the app, sign it with a key only you have, and copy it to the phone. It
needs Android 13 or later on a 64-bit ARM phone. The toolchain is in
[`android-dev-setup.md`](android-dev-setup.md).

## 1. Make your signing key (once)

```bash
mkdir -p -m 700 ~/keys
~/Android/jdk-21/bin/keytool -genkeypair -keystore ~/keys/microide.p12 \
  -alias microide -keyalg RSA -keysize 4096 -validity 10000 -dname "CN=microide"
```

It asks for a password twice. Keep the file and the password outside the repository,
and keep a copy of both: Android accepts an update only from the key that signed the
installed app. Without the key you have to uninstall the app first, which deletes its
hosts, its keys and every note that has not been synced.

## 2. Build and sign

```bash
JAVA_HOME=~/Android/jdk-21 tools/android/sign-apk.py ~/keys/microide.p12
```

It asks for the password, builds, and prints two lines:

```
signed: …/android/app/build/outputs/apk/release/app-release.apk
certificate SHA-256: …
```

Write the SHA-256 down the first time. It is the same on every later build; another
value means another key.

## 3. Install

By USB: turn on *Developer options → USB debugging* on the phone, connect it, accept
the question it shows, and run:

```bash
~/Android/sdk/platform-tools/adb devices        # the phone is listed as "device"
~/Android/sdk/platform-tools/adb -d install -r \
  android/app/build/outputs/apk/release/app-release.apk
```

`-d` picks the phone when an emulator runs too. `-r` updates an installed app and
keeps its data. Turn USB debugging off again afterwards if you do not use it.

Without USB: copy the APK to the phone, open it in the Files app, and allow that app
to install unknown apps when Android asks.

`INSTALL_FAILED_UPDATE_INCOMPATIBLE` means the installed app was signed with another
key (a debug build is). Sync its notes, uninstall it, and install again.

## 4. Prepare each computer the phone connects to

- It accepts SSH connections with a key, at an address the phone can reach: the same
  Wi-Fi, a VPN, or a jump host.
- It has `microide-server`. The desktop app installs it in
  `~/.local/share/microide/server/` when it opens a project on that computer. For the
  computer you build on, copy it there:

  ```bash
  install -Dm700 build/microide/microide-server ~/.local/share/microide/server/microide-server
  ```

Phone and server have to speak the same protocol. When they do not, the app says
which versions they are; update the older one. A server that is already running stays
the old one until it stops: `Remote: Stop Host Server` on the desktop stops it, and
ends the terminals open on it.

## 5. Set up the app

1. Set a screen lock on the phone if it has none.
2. **Keys → Make keys.** The terminal key opens terminals and needs your fingerprint
   or screen lock. The background key only syncs notes.
3. **Hosts → Add host:** address, port and user. Turn **Notes hub** on for the one
   computer your notes sync through, the one `notes.sync_host` names on your
   desktops.
4. Open the host. Add the lines it shows to `~/.ssh/authorized_keys` on that
   computer, whole and unchanged: the text before the background key is what limits
   it to notes. A jump host has its own lines.
5. Under **Check**, tap **Terminal key**. The first time it shows the computer's key;
   run the command it names on that computer, compare, and tap **Trust this key**.
   Then tap **Background key**. Both have to say *Ready*.
6. Turn on **Sync while closed** on the Notes sync page if notes and reminders should
   arrive without opening the app. It runs about once an hour.

## Reminders

The first time you set a reminder, Android asks whether the app may show
notifications; reminders need it. From Android 14 exact alarms are off for a new app: it says that reminders may ring late,
and **Settings** opens the page to allow them.

A reminder set on a computer rings on the phone only after the phone has synced it.

## Removing a phone

Delete its two lines from `~/.ssh/authorized_keys` on every computer (and on the jump
host). A lost phone cannot connect after that.
