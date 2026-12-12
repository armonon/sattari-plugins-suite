#!/usr/bin/env python3
"""Compare exact AU audio and callback CPU against immutable tuning candidate RC1.

The probe loads each supplied bundle directly, without registry lookup/install.
Timing is diagnostic unless a --require-cpu-*-headroom option is requested.
Bit-exact before/after audio, input, latency and same-schedule repeats always gate.
Cross-partition residuals must remain unchanged; static profiles require exactness.
Run timing on an otherwise idle machine, sequentially. This is not device/DAW QA.
"""
import argparse
import array
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import sys
import time


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inventory(bundle):
    files = {}
    for path in sorted(bundle.rglob("*")):
        name = path.relative_to(bundle).as_posix()
        mode = path.lstat().st_mode & 0o7777
        if path.is_symlink():
            path.resolve(strict=True).relative_to(bundle.resolve())
            files[name] = {"symlink": os.readlink(path), "mode": mode}
        elif path.is_file():
            files[name] = {"sha256": digest(path), "size": path.stat().st_size, "mode": mode}
    return files


def compare_audio(a, b):
    """Keep full residual measurements when an exact comparison fails."""
    same = a.stat().st_size == b.stat().st_size and digest(a) == digest(b)
    if same:
        return {"bitExact": True, "maxAbs": 0, "rms": 0, "unequalSamples": 0, "firstUnequal": None}
    aa, bb = array.array("f"), array.array("f")
    aa.frombytes(a.read_bytes()); bb.frombytes(b.read_bytes())
    if sys.byteorder != "little":
        aa.byteswap(); bb.byteswap()
    if len(aa) != len(bb):
        return {"bitExact": False, "baselineSamples": len(aa), "candidateSamples": len(bb)}
    square = 0.0; maximum = 0.0; unequal = 0; first = None
    for i, (x, y) in enumerate(zip(aa, bb)):
        difference = float(y) - x
        square += difference * difference
        maximum = max(maximum, abs(difference))
        if x != y:
            unequal += 1
            if first is None: first = i
    return {"bitExact": False, "maxAbs": maximum, "rms": (square / max(1, len(aa))) ** 0.5,
            "unequalSamples": unequal, "firstUnequal": first}


def validate_baseline(package):
    manifest = json.loads((package / "manifest.json").read_text())
    if manifest["candidate"] != "20261126.1":
        raise ValueError("Baseline must be the immutable 20261126.1 package")
    expected = {name.removeprefix("AU/POLY.component/"): entry for name, entry in manifest["files"].items()
                if name.startswith("AU/POLY.component/")}
    actual = inventory(package / "AU/POLY.component")
    if not expected or actual != expected:
        raise ValueError("Immutable baseline bundle does not match its official package manifest")
    return manifest, actual


def configurations(matrix, rates=None):
    selected = set(rates or (44100, 48000, 96000))
    if matrix == "smoke":
        return [(48000, block, 2, "default", auto) for block in (64, 128) for auto in (0, 1) if 48000 in selected]
    rows = [(rate, block, channels, profile, auto)
            for rate in (44100, 48000, 96000) for block in (64, 128)
            for channels in (1, 2) for profile in ("default", "full") for auto in (0, 1)]
    if matrix == "performance":
        return [row for row in rows if row[0] in selected]
    rows += [(rate, block, 2, profile, auto)
             for rate in (44100, 48000, 96000) for block in (64, 128)
             for profile in ("automation", "harmony") for auto in (0, 1)]
    # Irregular callbacks stress the carried sample grid, including automation
    # and host bypass/reset, without conflating their budgets with fixed64/128.
    rows += [(rate, 0, 2, profile, auto)
             for rate in (44100, 48000, 96000)
             for profile in ("default", "full", "automation", "harmony") for auto in (0, 1)]
    return [row for row in rows if row[0] in selected]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline-package", type=Path, required=True)
    parser.add_argument("--candidate-bundle", type=Path, required=True)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--raw-output", type=Path,
                        help="Optional separate directory for large raw renders; JSON/CSV/logs remain under --output.")
    parser.add_argument("--matrix", choices=("smoke", "performance", "full"), default="smoke")
    parser.add_argument("--rates", nargs="+", type=int, choices=(44100, 48000, 96000),
                        help="Explicitly restrict the reported rate scope; default includes all matrix rates.")
    parser.add_argument("--architecture", choices=("arm64", "x86_64"), default="arm64")
    parser.add_argument("--seconds", type=float, default=10)
    parser.add_argument("--repeats", type=int, default=1)
    parser.add_argument("--paced", action="store_true", help="Pace callbacks against the audio sample clock; use a short smoke run.")
    parser.add_argument("--require-cpu-p99-headroom", type=float,
                        help="Optional maximum p99 thread-CPU fraction of each fixed callback budget.")
    parser.add_argument("--require-cpu-max-headroom", type=float,
                        help="Optional maximum thread-CPU fraction, including startup, for fixed callback budgets; irregular rows are diagnostic.")
    args = parser.parse_args()
    if args.repeats < 1 or args.seconds < (9 if args.matrix == "full" else 2):
        parser.error("at least one repeat and enough audio for the selected matrix are required")
    cases = configurations(args.matrix, args.rates)
    if not cases: parser.error("selected matrix and sample rates have no cases")
    package = args.baseline_package.resolve()
    baseline = package / "AU/POLY.component"
    candidate = args.candidate_bundle.resolve()
    probe = args.probe.resolve()
    manifest, baseline_inventory = validate_baseline(package)
    before = {"baseline": baseline_inventory, "candidate": inventory(candidate), "probe": digest(probe)}
    if args.output.exists():
        raise ValueError("Refusing to overwrite existing evidence directory")
    args.output.mkdir(parents=True)
    raw_output = args.raw_output or args.output
    if raw_output != args.output:
        if raw_output.exists(): raise ValueError("Refusing to overwrite existing raw render directory")
        raw_output.mkdir(parents=True)
    result = {"schemaVersion": 1, "baselineCandidate": manifest["candidate"],
              "baselineSourceInventorySha256": manifest["sourceInventorySha256"],
              "baselineManifestSha256": digest(package / "manifest.json"),
              "baselineBundle": str(baseline), "candidateBundle": str(candidate),
              "probe": str(probe), "inputs": before, "architecture": args.architecture,
              "host": platform.platform(), "matrix": args.matrix, "rates": sorted({c[0] for c in cases}), "seconds": args.seconds,
              "repeats": args.repeats, "paced": args.paced, "startedUnix": time.time(), "cases": [], "passed": True}
    reference_outputs = {}
    partition_outputs = {}
    for rate, block, channels, profile, auto in cases:
        case_id = f"{rate}-{block}-{channels}-{profile}-autokey{auto}"
        row = {"id": case_id, "sampleRate": rate, "block": block, "channels": channels,
               "profile": profile, "autoKey": bool(auto), "runs": []}
        for repeat in range(args.repeats):
            records = {}
            # Alternate order on repeated pairs to reduce a consistent warmup,
            # thermal or frequency-scaling advantage for one binary.
            order = ("baseline", "candidate") if repeat % 2 == 0 else ("candidate", "baseline")
            for version in order:
                prefix = raw_output / f"{case_id}-r{repeat}-{version}"
                evidence_prefix = args.output / prefix.name
                bundle = baseline if version == "baseline" else candidate
                command = ["/usr/bin/arch", "-" + args.architecture, str(probe), str(bundle), str(prefix),
                           str(rate), str(block), str(channels), profile, str(auto), str(args.seconds), str(int(args.paced))]
                environment = dict(os.environ, SATTARI_SESSION_ID=f"poly-perf-{os.getpid()}-{case_id}-{repeat}-{version}")
                with evidence_prefix.with_suffix(".log").open("w") as log:
                    completed = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, env=environment)
                if completed.returncode:
                    raise RuntimeError(f"Probe failed ({completed.returncode}); inspect {evidence_prefix}.log")
                if raw_output != args.output:
                    for suffix in (".json", ".callbacks.csv"):
                        shutil.copy2(Path(str(prefix) + suffix), Path(str(evidence_prefix) + suffix))
                records[version] = {"command": command, "metadata": json.loads(prefix.with_suffix(".json").read_text()),
                                    "prefix": str(prefix), "audioSha256": digest(prefix.with_suffix(".f32")),
                                    "inputSha256": digest(Path(str(prefix) + ".input-planar.f32"))}
                # Independently rendered repeats of the same callback schedule
                # must match that version's first output sample for sample.
                key = (version, rate, channels, profile, auto, block)
                previous = reference_outputs.setdefault(key, prefix.with_suffix(".f32"))
                invariant = compare_audio(previous, prefix.with_suffix(".f32"))
                records[version]["repeatInvariant"] = invariant
                result["passed"] &= invariant["bitExact"]
                partition_key = (version, rate, channels, profile, auto)
                partition_reference = partition_outputs.setdefault(partition_key, prefix.with_suffix(".f32"))
                records[version]["partitionResidual"] = compare_audio(partition_reference, prefix.with_suffix(".f32"))
            a, b = records["baseline"], records["candidate"]
            residual = compare_audio(Path(a["prefix"] + ".f32"), Path(b["prefix"] + ".f32"))
            equal_input = a["inputSha256"] == b["inputSha256"]
            equal_latency = a["metadata"]["latencySamples"] == b["metadata"]["latencySamples"]
            result["passed"] &= residual["bitExact"] and equal_input and equal_latency
            # RC1 host-bypass recovery has a measured small rounding difference
            # across callback partitions. Preserve that exact per-schedule
            # reference and residual; do not mislabel baseline behavior a new
            # regression or weaken the before/after bit-exact requirement.
            partition_preserved = a["partitionResidual"] == b["partitionResidual"]
            static_partition_exact = profile == "automation" or a["partitionResidual"]["bitExact"]
            result["passed"] &= partition_preserved and static_partition_exact
            comparison = {"baseline": a, "candidate": b, "residual": residual,
                          "sameInput": equal_input, "sameLatency": equal_latency,
                          "partitionResidualPreserved": partition_preserved,
                          "staticPartitionExact": static_partition_exact}
            row["runs"].append(comparison)
            run_pass = (residual['bitExact'] and equal_input and equal_latency and partition_preserved
                        and static_partition_exact and a['repeatInvariant']['bitExact'] and b['repeatInvariant']['bitExact'])
            print(f"{'PASS' if run_pass else 'FAIL'} {case_id} r{repeat} "
                  f"CPU p99 {a['metadata']['cpu']['p99Us']:.1f}->{b['metadata']['cpu']['p99Us']:.1f} us "
                  f"input_equal={equal_input} latency_equal={equal_latency} partition_preserved={partition_preserved} "
                  f"residual={residual}", flush=True)
            if not a['partitionResidual']['bitExact']:
                print(f"  original partition residual: {a['partitionResidual']}", flush=True)
        row["medianCpuP99Us"] = {v: statistics.median(r[v]["metadata"]["cpu"]["p99Us"] for r in row["runs"])
                                  for v in ("baseline", "candidate")}
        row["cpuP99Speedup"] = row["medianCpuP99Us"]["baseline"] / row["medianCpuP99Us"]["candidate"]
        if args.require_cpu_p99_headroom is not None and block:
            row["cpuHeadroomPass"] = row["medianCpuP99Us"]["candidate"] <= args.require_cpu_p99_headroom * 1e6 * block / rate
            result["passed"] &= row["cpuHeadroomPass"]
            print(f"CPU_P99_GATE {'PASS' if row['cpuHeadroomPass'] else 'FAIL'} {case_id} "
                  f"fraction={row['medianCpuP99Us']['candidate'] * rate / (1e6 * block):.6f}", flush=True)
        row["maximumCpuBudgetFraction"] = max(r["candidate"]["metadata"][field]["maxBudgetFraction"]
                                             for r in row["runs"] for field in ("cpu", "startupCpu"))
        if args.require_cpu_max_headroom is not None and block:
            row["cpuMaximumHeadroomPass"] = row["maximumCpuBudgetFraction"] <= args.require_cpu_max_headroom
            result["passed"] &= row["cpuMaximumHeadroomPass"]
            print(f"CPU_MAX_GATE {'PASS' if row['cpuMaximumHeadroomPass'] else 'FAIL'} {case_id} "
                  f"fraction={row['maximumCpuBudgetFraction']:.6f} (includes startup)", flush=True)
        result["cases"].append(row)
        (args.output / "summary.json").write_text(json.dumps(result, indent=2) + "\n")
    after = {"baseline": inventory(baseline), "candidate": inventory(candidate), "probe": digest(probe)}
    if after != before:
        raise ValueError("A tested bundle or probe changed during qualification")
    result["finishedUnix"] = time.time()
    (args.output / "summary.json").write_text(json.dumps(result, indent=2) + "\n")
    print(f"{'PASS' if result['passed'] else 'FAIL'}: {len(result['cases'])} cases; {args.output / 'summary.json'}")
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
