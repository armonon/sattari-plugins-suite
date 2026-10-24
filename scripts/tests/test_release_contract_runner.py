import importlib.util
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

spec = importlib.util.spec_from_file_location(
    "runner", Path(__file__).resolve().parents[1] / "run_release_contracts.py")
runner = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runner)


class FakeCTest:
    def __init__(self, names=("Pass",), executable=None, failures=(), build_exit=0):
        self.tests = [{"name": name, "command": [str(executable or Path(sys.executable))]} for name in names]
        self.calls = []
        self.failures = failures
        self.build_exit = build_exit

    def __call__(self, command, **kwargs):
        self.calls.append((command, kwargs))
        if command[0] == "cmake":
            return subprocess.CompletedProcess(command, self.build_exit)
        if "--show-only=json-v1" in command:
            return subprocess.CompletedProcess(command, 0, json.dumps({"tests": self.tests}))
        name = next(t["name"] for t in self.tests if command[-1] == "^" + re.escape(t["name"]) + "$")
        failure = name in self.failures
        root = ET.Element("testsuite", tests="1", failures="1" if failure else "0", skipped="0", disabled="0")
        case = ET.SubElement(root, "testcase", name=name, status="run")
        if failure:
            ET.SubElement(case, "failure")
        ET.ElementTree(root).write(command[command.index("--output-junit") + 1])
        return subprocess.CompletedProcess(command, 8 if failure else 0)


class ContractRunnerTests(unittest.TestCase):
    def test_build_failure_does_not_run_stale_tests(self):
        fake = FakeCTest(build_exit=1)
        with patch.object(runner.subprocess, "run", side_effect=fake):
            self.assertEqual(runner.run(Path("build"), build_first=True), 1)
        self.assertEqual(len(fake.calls), 1)

    def test_build_uses_only_test_aggregate(self):
        fake = FakeCTest()
        with tempfile.TemporaryDirectory() as temp, patch.object(runner.subprocess, "run", side_effect=fake):
            self.assertEqual(runner.run(Path(temp), build_first=True, jobs=2), 0)
            self.assertEqual(fake.calls[0][0], [
                "cmake", "--build", temp, "--parallel", "2", "--target", "SattariReleaseContracts"])

    def test_each_test_gets_private_session_and_exact_name(self):
        fake = FakeCTest(("A+Contract", "A+ContractSmoke"))
        with tempfile.TemporaryDirectory() as temp, patch.object(runner.subprocess, "run", side_effect=fake):
            self.assertEqual(runner.run(Path(temp)), 0)
        self.assertEqual(fake.calls[1][0][-1], "^A\\+Contract$")
        identities = [call[1]["env"]["SATTARI_SESSION_ID"] for call in fake.calls[1:]]
        self.assertEqual(len(set(identities)), 2)
        self.assertTrue(all(len(value) <= 48 and value.startswith("gate-") for value in identities))

    def test_empty_inventory_fails(self):
        with patch.object(runner.subprocess, "run", side_effect=FakeCTest(())):
            self.assertEqual(runner.run(Path("build")), 1)

    def test_stemdeck_is_explicitly_skipped(self):
        fake = FakeCTest(("StemDeckSuite", "Pass"))
        with tempfile.TemporaryDirectory() as temp, patch.object(runner.subprocess, "run", side_effect=fake):
            self.assertEqual(runner.run(Path(temp)), 0)
        self.assertEqual(len(fake.calls), 2)

    def test_failed_or_missing_test_fails_gate_and_continues(self):
        fake = FakeCTest(("Missing", "Pass"), failures=("Missing",))
        with tempfile.TemporaryDirectory() as temp, patch.object(runner.subprocess, "run", side_effect=fake):
            self.assertEqual(runner.run(Path(temp)), 1)
        self.assertEqual(len(fake.calls), 3)

    def test_release_configuration_and_executable_hash_are_recorded(self):
        with tempfile.TemporaryDirectory() as temp:
            executable = Path(temp) / "contract"
            executable.write_bytes(b"actual tested binary")
            report = Path(temp) / "results.json"
            fake = FakeCTest(executable=executable)
            fake.tests[0]["command"].append("--fixture")
            with patch.object(runner.subprocess, "run", side_effect=fake):
                self.assertEqual(runner.run(Path(temp), True, 2, "Release", report), 0)
            evidence = json.loads(report.read_text())
            self.assertTrue(evidence["passed"])
            self.assertTrue(evidence["buildFirst"])
            self.assertEqual(evidence["buildExitCode"], 0)
            result = evidence["results"][0]
            self.assertEqual(result["executableSha256"], runner.fingerprint(executable))
            self.assertEqual(result["executionStatus"], "passed")
            self.assertEqual(result["ctestResultSha256"], runner.fingerprint(Path(result["ctestResultPath"])))
            self.assertIn("--config", fake.calls[0][0])
            self.assertIn("-C", fake.calls[1][0])
            self.assertIn("-C", fake.calls[2][0])

    def test_failed_build_replaces_old_green_report(self):
        with tempfile.TemporaryDirectory() as temp:
            report = Path(temp) / "results.json"
            report.write_text('{"passed":true}')
            with patch.object(runner.subprocess, "run", side_effect=FakeCTest(build_exit=1)):
                self.assertEqual(runner.run(Path(temp), True, report=report), 1)
            self.assertFalse(json.loads(report.read_text())["passed"])

    def test_changed_executable_cannot_be_reported_as_passed(self):
        with tempfile.TemporaryDirectory() as temp:
            executable = Path(temp) / "contract"
            executable.write_bytes(b"the tested binary")
            fake = FakeCTest(("Rebuilt",), executable=executable)
            def fake_run(command, **kwargs):
                result = fake(command, **kwargs)
                if "--output-junit" in command:
                    executable.write_bytes(b"a different binary")
                return result
            with patch.object(runner.subprocess, "run", side_effect=fake_run):
                self.assertEqual(runner.run(Path(temp)), 1)

    def test_zero_exit_without_fresh_xml_cannot_reuse_old_pass(self):
        with tempfile.TemporaryDirectory() as temp:
            report = Path(temp) / "results.json"
            fake = FakeCTest()
            with patch.object(runner.subprocess, "run", side_effect=fake):
                self.assertEqual(runner.run(Path(temp), report=report), 0)
            old = json.loads(report.read_text())["results"][0]["ctestResultPath"]
            def missing(command, **kwargs):
                if "--output-junit" in command:
                    return subprocess.CompletedProcess(command, 0)
                return fake(command, **kwargs)
            with patch.object(runner.subprocess, "run", side_effect=missing):
                self.assertEqual(runner.run(Path(temp), report=report), 1)
            data = json.loads(report.read_text())
            self.assertFalse(data["passed"])
            self.assertEqual(data["results"][0]["executionStatus"], "invalid")
            self.assertNotEqual(data["results"][0]["ctestResultPath"], old)
            self.assertTrue(Path(old).is_file())

    def test_unhashed_executable_cannot_pass_even_with_success_xml(self):
        with tempfile.TemporaryDirectory() as temp:
            fake = FakeCTest(executable=Path(temp) / "missing-contract")
            with patch.object(runner.subprocess, "run", side_effect=fake):
                self.assertEqual(runner.run(Path(temp)), 1)

    def test_malformed_wrong_duplicate_and_error_results_fail_closed(self):
        invalid = ["not XML", '<testsuite tests="0"/>',
                   '<testsuite tests="1"><testcase name="Wrong" status="run"/></testsuite>',
                   '<testsuite tests="1"><testcase name="Pass" status="run"/><testcase name="Pass" status="run"/></testsuite>',
                   '<testsuite tests="1"><testcase name="Pass" status="notrun"/></testsuite>',
                   '<testsuite tests="1"><testcase name="Pass" status="run"><error/></testcase></testsuite>']
        for xml in invalid:
            with self.subTest(xml=xml), tempfile.TemporaryDirectory() as temp:
                fake = FakeCTest()
                def bad_xml(command, **kwargs):
                    result = fake(command, **kwargs)
                    if "--output-junit" in command:
                        Path(command[command.index("--output-junit") + 1]).write_text(xml)
                    return result
                with patch.object(runner.subprocess, "run", side_effect=bad_xml):
                    self.assertEqual(runner.run(Path(temp)), 1)

    @unittest.skipUnless(shutil.which("ctest"), "CTest is required for isolated integration fixture")
    def test_real_ctest_pass_failure_and_runtime_skips(self):
        cases = [("pass", 0, "", 0, "passed"),
                 ("fail", 1, "", 1, "failed"),
                 ("skip-code", 1, "SKIP_RETURN_CODE 1", 1, "skipped"),
                 ("skip-output", 0, 'SKIP_REGULAR_EXPRESSION "skip me"', 1, "skipped")]
        for label, exit_code, properties, expected, status in cases:
            with self.subTest(case=label), tempfile.TemporaryDirectory() as temp:
                build = Path(temp)
                fixture = build / "contract.py"
                fixture.write_text(f'import sys\nprint("skip me")\nsys.exit({exit_code})\n')
                (build / "CTestTestfile.cmake").write_text(
                    f'add_test(Contract "{sys.executable}" "{fixture}")\n' +
                    (f'set_tests_properties(Contract PROPERTIES {properties})\n' if properties else ""))
                report = build / "result.json"
                self.assertEqual(runner.run(build, report=report), expected)
                data = json.loads(report.read_text())
                self.assertEqual(data["passed"], expected == 0)
                self.assertEqual(data["results"][0]["executionStatus"], status)
                self.assertTrue(Path(data["results"][0]["ctestResultPath"]).is_file())


if __name__ == "__main__":
    unittest.main()
