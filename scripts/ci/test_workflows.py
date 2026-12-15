"""Regression checks for workflow shell boundaries without GitHub or builds."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
SEEDS_EXPRESSION = "${{ inputs.seeds || '1-4' }}"


def asan_step() -> str:
    workflow = (ROOT / ".github/workflows/qa-deep.yml").read_text()
    match = re.search(
        r"^      - name: Run the GUI QA suite and the monkey on the ASan build\n"
        r"(.*?)(?=^      - |\Z)", workflow, re.MULTILINE | re.DOTALL)
    if match is None:
        raise AssertionError("the ASan QA step disappeared; update the positive-control fixture")
    return match.group(1)


class DispatchInputTests(unittest.TestCase):
    def test_seeds_expression_is_environment_data(self):
        step = asan_step()
        env, script = step.split("        run: |\n", 1)
        self.assertIn(f"MICROIDE_QA_ASAN_SEEDS: {SEEDS_EXPRESSION}", env)
        self.assertNotIn("${{", script, "dispatch inputs must not be interpolated into shell source")

    def test_shell_metacharacters_reach_wrapper_literally(self):
        script = asan_step().split("        run: |\n", 1)[1]
        script = "\n".join(line[10:] if line.startswith(" " * 10) else line
                           for line in script.splitlines())
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            (work / "tools").mkdir()
            wrapper = work / "tools/run-checks.sh"
            wrapper.write_text('#!/bin/sh\nset -eu\n[ "$1" = qa-asan ]\n'
                               'printf "%s" "$MICROIDE_QA_ASAN_SEEDS" > received\n')
            wrapper.chmod(0o755)
            # A dispatch runner interpolates expressions before starting bash.
            # This input executes commands if embedded inside double quotes.
            payload = '1-4"; touch injected; # $(touch substituted) `touch backtick`'
            script = script.replace("${{ github.event.inputs.seeds || '1-4' }}", payload)
            script = script.replace(SEEDS_EXPRESSION, payload)
            result = subprocess.run(["bash", "-eu", "-c", script], cwd=work,
                                    env={**os.environ, "MICROIDE_QA_ASAN_SEEDS": payload},
                                    capture_output=True, text=True, timeout=5)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((work / "received").read_text(), payload)
            self.assertFalse((work / "injected").exists())
            self.assertFalse((work / "substituted").exists())
            self.assertFalse((work / "backtick").exists())


class AptUpdateTests(unittest.TestCase):
    def test_every_host_update_goes_through_the_script(self):
        for workflow in sorted((ROOT / ".github/workflows").glob("*.yml")):
            for number, line in enumerate(workflow.read_text().splitlines(), 1):
                if re.search(r"\bsudo apt-get\b.*\bupdate\b", line):
                    self.fail(f"{workflow.name}:{number} updates apt directly; run scripts/ci/apt-update.sh")
        self.assertIn("scripts/ci/apt-update.sh", (ROOT / ".github/workflows/checks.yml").read_text())

    def run_script(self, sources, apt_exit=0):
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            sources_dir = work / "sources.list.d"
            sources_dir.mkdir()
            for name, text in sources.items():
                (sources_dir / name).write_text(text)
            bin_dir = work / "bin"
            bin_dir.mkdir()
            (bin_dir / "sudo").write_text('#!/bin/sh\nexec "$@"\n')
            (bin_dir / "apt-get").write_text(
                f'#!/bin/sh\nls "$MICROIDE_APT_SOURCES_DIR" > "{work}/seen"\nexit {apt_exit}\n')
            for tool in bin_dir.iterdir():
                tool.chmod(0o755)
            result = subprocess.run(
                [str(ROOT / "scripts/ci/apt-update.sh")],
                env={**os.environ, "PATH": f"{bin_dir}:{os.environ['PATH']}",
                     "MICROIDE_APT_SOURCES_DIR": str(sources_dir)},
                capture_output=True, text=True, timeout=5)
            seen = (work / "seen").read_text().split() if (work / "seen").exists() else None
            return result.returncode, seen

    def test_the_microsoft_source_is_dropped_before_the_update(self):
        code, seen = self.run_script({
            "microsoft-prod.list": "deb [arch=amd64] https://packages.microsoft.com/ubuntu/24.04/prod noble main\n",
            "ubuntu.sources": "URIs: http://archive.ubuntu.com/ubuntu/\n",
        })
        self.assertEqual(code, 0)
        self.assertEqual(seen, ["ubuntu.sources"])

    def test_an_archive_failure_still_fails_the_step(self):
        code, seen = self.run_script({"ubuntu.sources": "URIs: http://archive.ubuntu.com/ubuntu/\n"}, apt_exit=100)
        self.assertEqual(code, 100)
        self.assertEqual(seen, ["ubuntu.sources"])


if __name__ == "__main__":
    unittest.main()
