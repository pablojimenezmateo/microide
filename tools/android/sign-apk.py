#!/usr/bin/env python3
"""Builds the release APK and signs it with the user's keystore (design D10).

    tools/android/sign-apk.py <keystore>

The keystore password is read from the terminal without echo (from standard input
when that is not a terminal) and reaches apksigner only through a pipe: never a
command line, an environment or a file.
"""

import argparse
import getpass
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SDK = Path(os.environ.get("ANDROID_HOME", Path.home() / "Android/sdk"))
RELEASE = ROOT / "android/app/build/outputs/apk/release"
DIGEST_LABEL = "certificate SHA-256 digest:"


class SigningFailed(Exception):
    pass


def build_tool(name):
    versions = sorted((SDK / "build-tools").glob(f"*/{name}"), key=lambda path: [
        int(part) if part.isdigit() else part for part in path.parent.name.split(".")])
    if not versions:
        raise SigningFailed(f"no {name} under {SDK / 'build-tools'}")
    return versions[-1]


def tool_environment():
    java_home = os.environ.get("JAVA_HOME")
    if not java_home:
        return None
    return dict(os.environ, PATH=os.pathsep.join([str(Path(java_home) / "bin"), os.environ.get("PATH", "")]))


def read_password(stream):
    if stream.isatty():
        return getpass.getpass("Keystore password: ")
    return stream.readline().rstrip("\n")


def sign(unsigned, keystore, password, signed, apksigner, zipalign):
    aligned = signed.with_name(signed.name + ".aligned")
    try:
        subprocess.run([str(zipalign), "-f", "-p", "4", str(unsigned), str(aligned)],
                       check=True, capture_output=True)
        result = subprocess.run(
            [str(apksigner), "sign", "--ks", str(keystore), "--ks-pass", "stdin", "--v4-signing-enabled", "false",
             "--out", str(signed), str(aligned)],
            input=password + "\n", text=True, capture_output=True, env=tool_environment())
    finally:
        aligned.unlink(missing_ok=True)
    if result.returncode != 0:
        raise SigningFailed((result.stderr or result.stdout).strip())
    verified = subprocess.run([str(apksigner), "verify", "--print-certs", str(signed)],
                              text=True, capture_output=True, env=tool_environment())
    digests = [line.split(DIGEST_LABEL, 1)[1].strip() for line in verified.stdout.splitlines() if DIGEST_LABEL in line]
    if verified.returncode != 0 or len(digests) != 1:
        signed.unlink(missing_ok=True)
        raise SigningFailed(f"the signed APK does not verify: {(verified.stderr or verified.stdout).strip()}")
    return digests[0]


def main(argv):
    parser = argparse.ArgumentParser(description="Build the release APK and sign it with your keystore.")
    parser.add_argument("keystore", type=Path, help="the release keystore (PKCS12), kept outside the repository")
    keystore = parser.parse_args(argv).keystore
    if not keystore.is_file() or not os.access(keystore, os.R_OK):
        raise SigningFailed(f"{keystore} is not a readable keystore file")
    apksigner, zipalign = build_tool("apksigner"), build_tool("zipalign")
    password = read_password(sys.stdin)
    if not password:
        raise SigningFailed("no keystore password was given")
    subprocess.run(["./gradlew", "--no-daemon", "--console=plain", "assembleRelease"], cwd=ROOT / "android", check=True)
    signed = RELEASE / "app-release.apk"
    digest = sign(RELEASE / "app-release-unsigned.apk", keystore, password, signed, apksigner, zipalign)
    print(f"signed: {signed}")
    print(f"certificate SHA-256: {digest}")


if __name__ == "__main__":
    try:
        main(sys.argv[1:])
    except (SigningFailed, subprocess.CalledProcessError) as failure:
        sys.exit(f"sign-apk: {failure}")
