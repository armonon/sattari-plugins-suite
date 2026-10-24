#!/usr/bin/env python3
"""Run the complete CTest inventory serially with a private bus ID per test.

Never move/delete the user's session bus. Use CTest (rather than globbing built
binaries) so missing executables and argument-based regression tests cannot be
silently omitted from a green release gate. --build refreshes the explicit test
target; it does not build format wrappers, install plug-ins, or sign bundles.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import uuid
import xml.etree.ElementTree as ET


def fingerprint(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def execution_result(path: Path, name: str) -> tuple[str, str | None]:
    """CTest exit zero also covers runtime skips; require an executed pass."""
    try:
        root = ET.parse(path).getroot()
        cases = list(root.iter("testcase"))
        if root.tag != "testsuite" or len(cases) != 1 or cases[0].get("name") != name:
            return "invalid", "CTest result does not contain exactly the requested test"
        case = cases[0]
        if case.find("skipped") is not None or int(root.get("skipped", "0")):
            return "skipped", "CTest skipped the required contract"
        if (case.get("status") != "run" or int(root.get("tests", "0")) != 1
                or any(int(root.get(key, "0")) for key in ("failures", "errors", "disabled"))
                or any(case.find(key) is not None for key in ("failure", "error"))):
            return "failed", "CTest did not record an executed passing contract"
        return "passed", None
    except (OSError, ET.ParseError, ValueError) as error:
        return "invalid", "Missing or invalid fresh CTest result: " + type(error).__name__


def run(build: Path, build_first: bool = False, jobs: int = 2,
        config: str | None = None, report: Path | None = None) -> int:
    evidence = {"schemaVersion": 1, "startedUtc": datetime.now(timezone.utc).isoformat(),
                "buildDirectory": str(build), "configuration": config,
                "buildFirst": build_first, "results": [], "passed": False}
    def finish(code):
        evidence["completedUtc"] = datetime.now(timezone.utc).isoformat()
        evidence["passed"] = code == 0
        if report is not None:
            report.parent.mkdir(parents=True, exist_ok=True)
            temporary = report.with_suffix(report.suffix + ".partial")
            temporary.write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
            temporary.replace(report)
        return code

    if report is not None:
        report.parent.mkdir(parents=True, exist_ok=True)
        report.write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")

    configuration = ["-C", config] if config else []
    if build_first:
        command = ["cmake", "--build", str(build), "--parallel", str(jobs),
                   "--target", "SattariReleaseContracts"]
        if config:
            command += ["--config", config]
        result = subprocess.run(command)
        evidence["buildExitCode"] = result.returncode
        if result.returncode != 0:
            print("FAIL: qualification build failed; refusing to test stale executables", flush=True)
            return finish(1)
    inventory = subprocess.run(
        ["ctest", "--test-dir", str(build), *configuration, "--show-only=json-v1"],
        capture_output=True, text=True, check=True)
    tests = json.loads(inventory.stdout).get("tests", [])
    excluded = [test for test in tests if "stemdeck" in
                (test["name"] + " ".join(test.get("command", []))).lower()]
    for test in excluded:
        print(f"SKIP: {test['name']} (StemDeck is outside this release)", flush=True)
    evidence["excludedTests"] = [test["name"] for test in excluded]
    tests = [test for test in tests if test not in excluded]
    if not tests:
        print("FAIL: CTest inventory is empty; nothing was validated", flush=True)
        return finish(1)
    # A unique directory prevents an old XML report from satisfying a new run.
    # Keep raw results, including failures, even when --report was not requested.
    result_directory = build.resolve() / "Testing" / ("sattari-release-" + uuid.uuid4().hex)
    result_directory.mkdir(parents=True, exist_ok=False)
    evidence["ctestResultDirectory"] = str(result_directory)
    failed = []
    for index, test in enumerate(tests):
        name = test["name"]
        command = test.get("command", [])
        executable = Path(command[0]) if command else None
        before = fingerprint(executable) if executable and executable.is_file() else None
        env = dict(os.environ, SATTARI_SESSION_ID="gate-" + uuid.uuid4().hex)
        result_path = result_directory / f"{index}.xml"
        result = subprocess.run(
            ["ctest", "--test-dir", str(build), *configuration, "--output-on-failure",
             "--timeout", "300", "--no-tests=error", "--output-junit", str(result_path),
             "-R", "^" + re.escape(name) + "$"], env=env)
        execution_status, execution_error = execution_result(result_path, name)
        after = fingerprint(executable) if executable and executable.is_file() else None
        changed = before != after
        if changed:
            print(f"FAIL: executable changed during testing: {name}", flush=True)
        if execution_error:
            print(f"FAIL: {name}: {execution_error}", flush=True)
        passed = result.returncode == 0 and not changed and before is not None and execution_status == "passed"
        evidence["results"].append({"name": name, "command": command,
                                    "exitCode": 0 if passed else (result.returncode or 1),
                                    "ctestExitCode": result.returncode,
                                    "executionStatus": execution_status,
                                    "executionError": execution_error,
                                    "ctestResultPath": str(result_path),
                                    "ctestResultSha256": fingerprint(result_path) if result_path.is_file() else None,
                                    "executableSha256": before})
        if not passed:
            failed.append(name)
    print(f"Release contracts: {len(tests) - len(failed)}/{len(tests)} passed", flush=True)
    if failed:
        print("FAILED: " + ", ".join(failed), flush=True)
    return finish(1 if failed else 0)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("--build", action="store_true", dest="build_first",
                        help="Build the test-only SattariReleaseContracts target first")
    parser.add_argument("--jobs", type=int, default=2, help="Build parallelism (default: 2)")
    parser.add_argument("--config", help="Multi-configuration build configuration (e.g. Release)")
    parser.add_argument("--report", type=Path, help="Write machine-readable results and executable hashes")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    try:
        raise SystemExit(run(args.build.resolve(), args.build_first, args.jobs, args.config, args.report))
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Release contracts failed: {error}", flush=True)
        raise SystemExit(1)
