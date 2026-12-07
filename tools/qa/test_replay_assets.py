"""A replay runs the app with the bundled assets its run had (run.binary_as_run).

The soak installed its binaries without the assets directory, so its runs drew
the fallback DejaVu Sans Mono (16 px lines) where a replay with the build tree's
binary drew the bundled JetBrains Mono (18 px lines): every click on text after
the first layout landed on another line, and the replay left the run's path
(soak 366b10a6ddab, action 29: a double-click selected a word the run's click
had missed)."""

import tempfile
import unittest
from pathlib import Path

import app_bundle
import run


def fake_build(root: Path, assets: bool) -> Path:
    root.mkdir(parents=True)
    binary = root / "microide"
    binary.write_bytes(b"app")
    (root / "microide-server").write_bytes(b"server")
    if assets:
        (root / "assets" / "fonts").mkdir(parents=True)
        (root / "assets" / "fonts" / "JetBrainsMono-Regular.ttf").write_bytes(b"font")
    return binary


class BundledAssetsTests(unittest.TestCase):
    def test_a_binary_finds_the_assets_installed_beside_it(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertIsNotNone(app_bundle.bundled_assets(fake_build(Path(tmp) / "with", True)))
            self.assertIsNone(app_bundle.bundled_assets(fake_build(Path(tmp) / "without", False)))

    def test_a_run_without_assets_replays_on_a_copy_without_them(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = fake_build(Path(tmp) / "build" / "microide", True)
            # A replay's output beside the build tree: the app's
            # ../../microide/assets candidate reaches back into the build.
            with run.binary_as_run({"assets": False}, binary, Path(tmp) / "build" / "replay") as replayed:
                self.assertIsNone(app_bundle.bundled_assets(replayed))
                self.assertEqual(replayed.read_bytes(), b"app")
                self.assertEqual((replayed.parent / "microide-server").read_bytes(), b"server")
            self.assertFalse(replayed.exists(), "the copy goes with the replay")

    def test_a_run_with_assets_replays_on_a_copy_that_has_them(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = fake_build(Path(tmp) / "bare", False)
            with run.binary_as_run({"assets": True}, binary, Path(tmp) / "out") as replayed:
                self.assertIsNotNone(app_bundle.bundled_assets(replayed))

    def test_a_binary_already_as_the_run_had_it_is_used_as_it_is(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = fake_build(Path(tmp) / "build", True)
            for record in ({"assets": True}, {}):
                with run.binary_as_run(record, binary, Path(tmp) / "out") as replayed:
                    self.assertEqual(replayed, binary)


if __name__ == "__main__":
    unittest.main()
