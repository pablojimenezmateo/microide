import importlib.util
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import unittest.mock
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("sign_apk", HERE / "sign-apk.py")
sign_apk = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sign_apk)

JAVA_HOME = Path(os.environ.get("JAVA_HOME", Path.home() / "Android/jdk-21"))
KEYTOOL = JAVA_HOME / "bin/keytool"
PASSWORD = "throwaway-store-pass"
MANIFEST = """<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="test.signing">
  <uses-sdk android:minSdkVersion="33" android:targetSdkVersion="33"/>
  <application/>
</manifest>
"""
STAND_IN = """import json, os, sys
argv = sys.argv[1:]
record = {"argv": argv, "environ": dict(os.environ), "stdin": sys.stdin.read() if argv[0] == "sign" else ""}
with open(os.environ["STAND_IN_RECORD"], "a") as out:
    out.write(json.dumps(record) + "\\n")
if argv[0] == "sign":
    open(argv[argv.index("--out") + 1], "wb").close()
else:
    print("Signer #1 certificate SHA-256 digest: 00ff")
"""


def platform_jar():
    jars = sorted((sign_apk.SDK / "platforms").glob("android-*/android.jar"))
    return jars[-1] if jars else None


TOOLS = KEYTOOL.exists() and platform_jar() is not None and all(
    (sign_apk.SDK / "build-tools").glob(f"*/{name}") for name in ("apksigner", "zipalign", "aapt2"))


@unittest.skipUnless(TOOLS, "needs the Android SDK's build-tools and platform, and a JDK's keytool")
class SignApkTests(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="sign-apk-test-"))
        self.addCleanup(shutil.rmtree, self.dir)
        manifest = self.dir / "AndroidManifest.xml"
        manifest.write_text(MANIFEST)
        self.unsigned = self.dir / "unsigned.apk"
        subprocess.run([str(sign_apk.build_tool("aapt2")), "link", "-o", str(self.unsigned), "--manifest", str(manifest),
                        "-I", str(platform_jar())], check=True, capture_output=True)
        self.keystore = self.dir / "release.p12"
        subprocess.run([str(KEYTOOL), "-genkeypair", "-keystore", str(self.keystore), "-storetype", "PKCS12",
                        "-storepass:env", "THROWAWAY_PASSWORD", "-alias", "release", "-keyalg", "EC",
                        "-groupname", "secp256r1", "-dname", "CN=throwaway", "-validity", "1"],
                       check=True, capture_output=True, env=dict(os.environ, THROWAWAY_PASSWORD=PASSWORD))
        self.signed = self.dir / "signed.apk"

    def sign(self, password, apksigner=None):
        return sign_apk.sign(self.unsigned, self.keystore, password, self.signed,
                             apksigner or sign_apk.build_tool("apksigner"), sign_apk.build_tool("zipalign"))

    def test_the_signed_apk_verifies_and_its_digest_is_the_keystores(self):
        digest = self.sign(PASSWORD)
        certificate = subprocess.run([str(KEYTOOL), "-exportcert", "-rfc", "-keystore", str(self.keystore),
                                      "-storepass:env", "THROWAWAY_PASSWORD", "-alias", "release"],
                                     check=True, capture_output=True, text=True,
                                     env=dict(os.environ, THROWAWAY_PASSWORD=PASSWORD)).stdout
        printed = subprocess.run([str(KEYTOOL), "-printcert", "-v"], input=certificate, check=True,
                                 capture_output=True, text=True).stdout
        self.assertIn(digest.upper(), printed.replace(":", "").upper())
        self.assertEqual(sorted(path.name for path in self.dir.iterdir()),
                         ["AndroidManifest.xml", "release.p12", "signed.apk", "unsigned.apk"])

    def test_a_wrong_password_leaves_no_apk(self):
        with self.assertRaises(sign_apk.SigningFailed) as failure:
            self.sign("not-the-password")
        self.assertIn("password", str(failure.exception).lower())
        self.assertFalse(self.signed.exists())

    def test_the_password_reaches_apksigner_on_stdin_only(self):
        stand_in = self.dir / "apksigner"
        stand_in.write_text(f"#!{sys.executable}\n{STAND_IN}")
        stand_in.chmod(0o700)
        record = self.dir / "record.jsonl"
        os.environ["STAND_IN_RECORD"] = str(record)
        self.addCleanup(os.environ.pop, "STAND_IN_RECORD")
        self.assertEqual(self.sign(PASSWORD, apksigner=stand_in), "00ff")
        calls = [json.loads(line) for line in record.read_text().splitlines()]
        self.assertEqual([call["argv"][0] for call in calls], ["sign", "verify"])
        self.assertEqual(calls[0]["stdin"], PASSWORD + "\n")
        for call in calls:
            self.assertNotIn(PASSWORD, " ".join(call["argv"]))
            self.assertNotIn(PASSWORD, json.dumps(call["environ"]))


class ReadPasswordTests(unittest.TestCase):
    def test_a_password_piped_in_is_one_line(self):
        self.assertEqual(sign_apk.read_password(io.StringIO("secret with spaces\nnext\n")), "secret with spaces")


@unittest.skipUnless(TOOLS, "needs the Android SDK's build-tools")
class NothingIsBuiltBeforeTheInputsAreGoodTests(unittest.TestCase):
    def setUp(self):
        self.built = []
        real_run = subprocess.run

        def run(argv, *args, **kwargs):
            if argv and argv[0] == "./gradlew":
                self.built.append(argv)
                raise AssertionError("the release build started")
            return real_run(argv, *args, **kwargs)

        patcher = unittest.mock.patch.object(sign_apk.subprocess, "run", run)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.dir = Path(tempfile.mkdtemp(prefix="sign-apk-test-"))
        self.addCleanup(shutil.rmtree, self.dir)

    def main_with(self, keystore, typed):
        with unittest.mock.patch.object(sign_apk.sys, "stdin", io.StringIO(typed)):
            sign_apk.main([str(keystore)])

    def test_a_missing_keystore_fails_before_the_password_or_the_build(self):
        with self.assertRaises(sign_apk.SigningFailed) as failure:
            self.main_with(self.dir / "absent.p12", "a-password\n")
        self.assertIn("not a readable keystore", str(failure.exception))
        self.assertEqual(self.built, [])

    def test_no_password_fails_before_the_build(self):
        keystore = self.dir / "release.p12"
        keystore.write_bytes(b"not read before the password")
        with self.assertRaises(sign_apk.SigningFailed) as failure:
            self.main_with(keystore, "\n")
        self.assertIn("no keystore password", str(failure.exception))
        self.assertEqual(self.built, [])


if __name__ == "__main__":
    unittest.main()
