"""A build's copy in the soak's binary store carries the app's bundled assets
(soak.install_binary). Without them every soak run drew the fallback system
font and no bundled theme: the soak tested an app no user runs, and its records
did not replay on the build tree's binary (soak 366b10a6ddab)."""
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parents[0] / "qa"))
import app_bundle  # noqa: E402
import soak  # noqa: E402


class InstallBinaryTests(unittest.TestCase):
    def test_the_stored_binary_finds_its_bundled_assets(self):
        with tempfile.TemporaryDirectory() as tmp:
            build = Path(tmp) / "build"
            (build / "assets" / "themes").mkdir(parents=True)
            (build / "assets" / "themes" / "default.microide").write_text("theme")
            (build / "microide").write_bytes(b"app")
            (build / "microide-server").write_bytes(b"server")
            target = Path(tmp) / "bin" / "default" / "abc"
            stored = soak.install_binary(build / "microide", target)
            self.assertEqual(stored, target / "microide")
            self.assertEqual((target / "microide-server").read_bytes(), b"server")
            assets = app_bundle.bundled_assets(stored)
            self.assertIsNotNone(assets)
            self.assertEqual((assets / "themes" / "default.microide").read_text(), "theme")


if __name__ == "__main__":
    unittest.main()
