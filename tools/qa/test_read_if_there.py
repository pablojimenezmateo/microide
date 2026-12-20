"""A wait on a file that something else is replacing must not raise while the
file is gone: git rewrites a file by unlinking it and creating it again."""
import pathlib
import tempfile
import types
import unittest

import flows_common


class ReadIfThere(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.app = types.SimpleNamespace(project=pathlib.Path(self.directory.name))

    def test_a_file_that_is_gone_reads_as_none(self) -> None:
        self.assertIsNone(flows_common.read_if_there(self.app, "gone.txt"))
        with self.assertRaises(FileNotFoundError):
            flows_common.read(self.app, "gone.txt")

    def test_a_file_that_is_there_reads_as_its_text(self) -> None:
        (self.app.project / "there.txt").write_text("line 30\n")
        self.assertEqual(flows_common.read_if_there(self.app, "there.txt"), "line 30\n")

    def test_a_file_that_cannot_be_read_yet_reads_as_none(self) -> None:
        path = self.app.project / "copying.txt"
        path.write_text("half")
        path.chmod(0o200)
        self.assertIsNone(flows_common.read_if_there(self.app, "copying.txt"))

    def test_a_directory_of_that_name_reads_as_none(self) -> None:
        (self.app.project / "folder").mkdir()
        self.assertIsNone(flows_common.read_if_there(self.app, "folder"))


if __name__ == "__main__":
    unittest.main()
