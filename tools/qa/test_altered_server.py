"""The altered server starts where nothing but Python is installed: the C++ tests
run it as the host's server, on machines without the GUI driver's packages."""
import subprocess
import sys
import unittest
from pathlib import Path

ALTERED_SERVER = Path(__file__).resolve().parent / "altered_server.py"


class AlteredServerTests(unittest.TestCase):
    def test_it_needs_the_standard_library_alone(self):
        without_packages = [sys.executable, "-S", str(ALTERED_SERVER)]
        ran = subprocess.run([*without_packages, "no-rules.json", "/bin/echo", "version"],
                             capture_output=True, text=True, check=False)
        self.assertEqual((ran.returncode, ran.stdout), (0, "version\n"), ran.stderr)


if __name__ == "__main__":
    unittest.main()
