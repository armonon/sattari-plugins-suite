#!/usr/bin/env python3
"""Compare Auto Pitch render modes and host block sizes on private audio.

This is a release gate, not an accuracy score. A failure preserves all WAVs and
traces for diagnosis. Use an owned/cleared vocal; outputs must remain private.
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
import uuid
import wave


def pcm16(path):
    with wave.open(str(path), "rb") as stream:
        if stream.getsampwidth() != 2:
            raise ValueError(f"Expected benchmark PCM16 output: {path}")
        layout = (stream.getframerate(), stream.getnchannels(), stream.getnframes())
        samples = array.array("h", stream.readframes(stream.getnframes()))
    if sys.byteorder != "little":
        samples.byteswap()
    return layout, samples


def compare(left, right, threshold):
    layout, a = pcm16(left)
    other, b = pcm16(right)
    if layout != other or not a:
        return {"passed": False, "reason": "Mismatched or empty render lengths/layouts"}
    energy = sum((int(x) - int(y)) ** 2 for x, y in zip(a, b))
    rms = math.sqrt(energy / len(a)) / 32768.0
    db = 20 * math.log10(rms) if rms else None
    return {"passed": rms <= 10 ** (threshold / 20), "sampleIdentical": energy == 0,
            "differenceRmsDbfs": db, "differenceRms": rms,
            "peakDifference": max(abs(int(x) - int(y)) for x, y in zip(a, b)) / 32768.0,
            "nonSilent": any(a) and any(b)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bench", type=Path, required=True)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--seconds", type=float, default=12)
    parser.add_argument("--threshold-dbfs", type=float, default=-60)
    args = parser.parse_args()
    if not math.isfinite(args.seconds) or not 0 < args.seconds <= 120:
        parser.error("--seconds must be in (0, 120]")
    if not math.isfinite(args.threshold_dbfs) or not -120 <= args.threshold_dbfs <= -20:
        parser.error("--threshold-dbfs must be in [-120, -20]")
    bench, source, out = args.bench.resolve(), args.input.resolve(), args.output_dir.resolve()
    if out.exists() and any(out.iterdir()):
        parser.error("Use an empty output directory to preserve prior evidence")
    out.mkdir(parents=True, exist_ok=True)
    fixture = out / "input.wav"
    with wave.open(str(source), "rb") as reader:
        with wave.open(str(fixture), "wb") as writer:
            writer.setparams(reader.getparams())
            writer.writeframes(reader.readframes(round(args.seconds * reader.getframerate())))
    report = {"truthLabel": "Internal render parity gate; not vocal accuracy or DAW qualification",
              "benchSha256": hashlib.sha256(bench.read_bytes()).hexdigest(),
              "fixtureSha256": hashlib.sha256(fixture.read_bytes()).hexdigest(),
              "thresholdDbfs": args.threshold_dbfs, "runs": [], "comparisons": []}
    for auto in (False, True):
        for block in (512, 1024):
            for offline in (False, True):
                name = f"autokey-{int(auto)}-block-{block}-offline-{int(offline)}"
                command = [str(bench), str(fixture), "--output", str(out / (name + ".wav")),
                           "--trace", str(out / (name + ".json")), "--amount", "1",
                           "--speed", "0.85", "--block", str(block), "--manual-key-untouched"]
                if auto:
                    command.append("--auto-key")
                if offline:
                    command.append("--nonrealtime")
                with (out / (name + ".log")).open("w") as log:
                    result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                                            env={**os.environ, "SATTARI_SESSION_ID": "parity-" + uuid.uuid4().hex},
                                            timeout=600)
                report["runs"].append({"name": name, "exitCode": result.returncode})
                (out / "report.json").write_text(json.dumps(report, indent=2) + "\n")
                if result.returncode:
                    raise RuntimeError(f"Benchmark failed; see {out / (name + '.log')}")
                metadata = json.loads((out / (name + ".json")).read_text())
                if (bool(metadata["autoKey"]) != auto or bool(metadata["nonRealtime"]) != offline
                        or metadata["blockSize"] != block or bool(metadata["manualKeyExplicit"])
                        or not math.isclose(metadata["amount"], 1.0, abs_tol=1e-6)
                        or not math.isclose(metadata["speed"], 0.85, abs_tol=1e-6)):
                    raise RuntimeError("Benchmark did not apply the requested mode, buffer or parameters")
        def audio(block, offline):
            return out / f"autokey-{int(auto)}-block-{block}-offline-{int(offline)}.wav"
        pairs = [("mode at 512", audio(512, False), audio(512, True)),
                 ("mode at 1024", audio(1024, False), audio(1024, True)),
                 ("blocks 512 vs 1024", audio(512, False), audio(1024, False))]
        for label, left, right in pairs:
            comparison = compare(left, right, args.threshold_dbfs)
            comparison["passed"] &= comparison.get("nonSilent", False)
            report["comparisons"].append({"autoKey": auto, "comparison": label, **comparison})
    report["passed"] = all(item["passed"] for item in report["comparisons"])
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
