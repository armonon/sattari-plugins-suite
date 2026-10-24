#!/usr/bin/env python3
"""Acquisition/CLI regression probes; NOT a real-singer key-accuracy benchmark.

Keeps generated audio/traces outside source control in the supplied output dir.
Use the same fixtures with before/after executables. Historical OpenClaw metrics
remain attached to their original datasets, splits and binaries.
"""
import argparse
import array
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import wave


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bench", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    bench = args.bench.resolve()
    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    records = []
    for root in range(12):
        for kind in ("single", "detuned", "melody"):
            melody = kind == "melody"
            name = f"{kind}-{root}"
            wav = out / (name + ".wav")
            trace = out / (name + ".json")
            sequence = [0, 4, 7, 4, 0, 7, 9, 7, 4, 0, 0, 4, 7, 7, 4, 0, 7, 4, 0, 0]
            samples = array.array("h")
            phase = 0.0
            for i in range(48000 * (6 if melody else 1)):
                note = 60 + root + (sequence[int(i / (48000 * .26)) % len(sequence)] if melody else 0)
                if kind == "detuned":
                    note -= 0.55  # B3+45c and its transpositions
                samples.append(round(10000 * math.sin(phase)))
                phase += 2 * math.pi * 440 * 2 ** ((note - 69) / 12) / 48000
            if sys.byteorder != "little":
                samples.byteswap()
            with wave.open(str(wav), "wb") as writer:
                writer.setparams((1, 2, 48000, 0, "NONE", "not compressed"))
                writer.writeframes(samples.tobytes())
            env = dict(os.environ, SATTARI_SESSION_ID=f"autokey-acquisition-{os.getpid()}-{name}")
            command = [str(bench), str(wav), "--trace", str(trace), "--auto-key",
                       "--manual-key-untouched", "--nonrealtime", "--block", "512"]
            subprocess.run(command, check=True, capture_output=True, env=env)
            data = json.loads(trace.read_text())
            if data.get("autoKey") is not True or data.get("manualKeyExplicit") is not False:
                raise RuntimeError("benchmark did not actually enable untouched AutoKey")
            accepted = [f for f in data["frames"] if f["keyConfidence"] >= .10]
            last = data["frames"][-1]
            # Major and relative minor share the correction note set. This probe
            # requires the labelled major root, matching the existing core fixture.
            passed = (last["usedRoot"] == root and last["usedScale"] == 0
                      and last["keyConfidence"] >= .10) if melody else not accepted
            records.append(dict(name=name, passed=passed, acceptedBlocks=len(accepted),
                                firstAcceptedSeconds=accepted[0]["timeSec"] if accepted else None,
                                finalRoot=last["usedRoot"], finalScale=last["usedScale"],
                                finalConfidence=last["keyConfidence"]))
    # Unknown/missing options must not produce a plausible successful benchmark.
    invalid_options = (["--auto-kee"], ["--block", "0"], ["--trace"],
                       ["--block", "512junk"], ["--block", "1.5"], ["--block", "1e999"],
                       ["--amount", "nan"], ["--amount", "oops"], ["--amount", "1.1"],
                       ["--speed", "inf"], ["--speed", "-0.1"], ["--speed", "0.5junk"],
                       ["--key", "oops"], ["--scale", "oops"], ["--intent-mode", "oops"])
    for invalid in invalid_options:
        result = subprocess.run([str(bench), str(wav), "--smoke", *invalid], capture_output=True)
        if result.returncode != 1 or b"FAIL:" not in result.stderr:
            raise RuntimeError(f"invalid options accepted: {invalid}")
    report = dict(scope="synthetic acquisition and CLI only; no held-out accuracy claim",
                  executableSha256=hashlib.sha256(bench.read_bytes()).hexdigest(),
                  invalidOptionCases=len(invalid_options),
                  cases=records, passed=sum(r["passed"] for r in records), total=len(records))
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))
    return 0 if report["passed"] == report["total"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
