"""Run a timeline probe over the cases that once lost the start of an export.

Every case must return the exact delayed dry signal, before and across song
position zero, with and without a seek.
Usage: timeline.py au|vst3 PROBE BUNDLE arm64|x86_64
"""
import subprocess
import sys
import tempfile

kind, probe, bundle, arch = sys.argv[1:5]
failures = cases = 0
with tempfile.TemporaryDirectory() as folder:
    for rate, block in ((48000, 128), (96000, 64)):
        for start in (-8192, 0):
            for mode in ("continuous", "seek"):
                for clock in (("transport", "fallback") if kind == "au" else (None,)):
                    cases += 1
                    command = ["/usr/bin/arch", "-" + arch, probe, bundle, f"{folder}/case{cases}",
                               str(rate), str(block), str(start), "32768", mode]
                    result = subprocess.run(command + ([clock] if clock else []), capture_output=True, text=True)
                    text = (result.stdout + result.stderr).strip()
                    ok = result.returncode == 0 and "exactDelayedDry=1 firstUnequalFrame=-1" in text
                    failures += not ok
                    print("PASS" if ok else "FAIL", rate, block, start, mode, clock or "", "|", text[-300:])
print(f"{cases} cases, {failures} failures")
sys.exit(bool(failures))
