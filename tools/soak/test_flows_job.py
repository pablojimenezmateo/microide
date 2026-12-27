"""The flows job: the suite's scenarios as a soak job."""
import importlib.util
import json
import random
import re
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import minimize  # noqa: E402


def load_soak():
    spec = importlib.util.spec_from_file_location("soak_flows_under_test", HERE / "soak.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


class FlowsJobTests(unittest.TestCase):
    def setUp(self):
        self.soak = load_soak()
        self.job = next(j for j in self.soak.JOB_TYPES if j.name == "flows")

    def test_its_profile_is_the_one_the_driver_plays_scenarios_for(self):
        driver = (HERE.parent / "qa" / "run.py").read_text()
        self.assertEqual(re.search(r'^FLOWS_PROFILE = "([^"]+)"', driver, re.M).group(1), self.job.profile)
        self.assertFalse(self.job.matrix, "a scenario's clicks are written for the default window")

    def test_the_coverage_job_draws_it(self):
        coverage = next(j for j in self.soak.JOB_TYPES if j.name == "coverage")
        drawn = {self.soak.job_profile(coverage, random.Random(seed)) for seed in range(400)}
        self.assertIn(self.job.profile, drawn)


class CliJobTests(unittest.TestCase):
    def setUp(self):
        self.soak = load_soak()
        self.job = next(j for j in self.soak.JOB_TYPES if j.name == "cli")

    def test_its_profile_is_the_one_the_driver_plays_the_command_line_modes_for(self):
        driver = (HERE.parent / "qa" / "run.py").read_text()
        self.assertEqual(re.search(r'^CLI_PROFILE = "([^"]+)"', driver, re.M).group(1), self.job.profile)

    def test_the_coverage_job_draws_it(self):
        coverage = next(j for j in self.soak.JOB_TYPES if j.name == "coverage")
        drawn = {self.soak.job_profile(coverage, random.Random(seed)) for seed in range(2000)}
        self.assertIn(self.job.profile, drawn)


class RemoteFlowsJobTests(unittest.TestCase):
    def setUp(self):
        self.soak = load_soak()
        self.job = next(j for j in self.soak.JOB_TYPES if j.name == "remote-flows")

    def test_its_profile_is_the_one_the_driver_plays_the_remote_groups_for(self):
        driver = (HERE.parent / "qa" / "run.py").read_text()
        self.assertEqual(re.search(r'^REMOTE_FLOWS_PROFILE = "([^"]+)"', driver, re.M).group(1), self.job.profile)
        self.assertFalse(self.job.matrix)

    def test_its_host_holds_a_clone_of_the_repository(self):
        self.assertEqual(self.job.project, "repo")
        self.assertEqual({j.profile for j in self.soak.JOB_TYPES if j.project == "repo"},
                         set(self.soak.REPOSITORY_PROFILES))

    def test_the_coverage_job_draws_it(self):
        coverage = next(j for j in self.soak.JOB_TYPES if j.name == "coverage")
        drawn = {self.soak.job_profile(coverage, random.Random(seed)) for seed in range(2000)}
        self.assertIn(self.job.profile, drawn)


class ScenarioMinimizeTests(unittest.TestCase):
    def test_a_scenario_record_is_kept_whole(self):
        record = {"scenario": "control-spec", "actions": [{"key": "a"}, {"key": "b"}]}
        with tempfile.TemporaryDirectory() as scratch:
            report = minimize.scenario_kept_whole(record, Path(scratch), 1)
            self.assertEqual(report, {"reproduced": True, "actions": 2, "from": 2, "tests": 1, "stopped": None})
            self.assertEqual(json.loads((Path(scratch) / "minimal.json").read_text()), record)

    def test_a_monkey_record_is_left_to_the_minimiser(self):
        with tempfile.TemporaryDirectory() as scratch:
            self.assertIsNone(minimize.scenario_kept_whole({"actions": [{"key": "a"}]}, Path(scratch), 1))
            self.assertFalse((Path(scratch) / "minimal.json").exists())


if __name__ == "__main__":
    unittest.main()
