"""Prepare local, delay-compensated comparisons; never score or publish audio."""
import hashlib
import importlib.util
import json
from pathlib import Path
import secrets
import sys

ROOT = Path(__file__).resolve().parents[3]
BUILD = ROOT / "build/local"
RENDERS = Path("/Users/lillypad/Desktop/vocal test/suite-rc3-renders-2026-10-03")
OUTPUT = Path("/Users/lillypad/Desktop/vocal test/suite-rc3-listening-2026-10-03")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def main():
    if OUTPUT.exists():
        raise ValueError("Refusing to replace an existing listening session")
    module_path = ROOT / "scripts/build_listening_package.py"
    spec = importlib.util.spec_from_file_location("listening", module_path)
    listening = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(listening)
    probe_path = BUILD / "launch-latency-probe.json"
    probe = json.loads(probe_path.read_text())
    delays = {}
    for row in probe["rates"]:
        delays.setdefault(row["sampleRate"], set()).add(row["latencySamples"])
    if any(len(values) != 1 or next(iter(values)) <= 0 for values in delays.values()):
        raise ValueError("Listening modes disagree about latency")
    delays = {rate: next(iter(values)) for rate, values in delays.items()}
    manifest = json.loads(listening.MANIFEST.read_text())
    source_paths = {Path(clip["source_path"]).resolve() for clip in manifest["clips"]}
    load = listening.load
    inputs = []
    for clip in manifest["clips"]:
        if clip["cleared_for_internal_eval"] is not True:
            raise ValueError("Uncleared source audio")
        paths = [Path(clip["source_path"]),
                 RENDERS / (clip["clip_id"] + "-natural.wav"),
                 RENDERS / (clip["clip_id"] + "-natural_hard.wav")]
        dimensions = set()
        for path in paths:
            samples, rate = load(path)
            if rate not in delays or len(samples) <= delays[rate]:
                raise ValueError("Missing latency measurement or short audio")
            if not listening.np.isfinite(samples).all() or not listening.np.any(samples):
                raise ValueError("Non-finite or silent audio")
            dimensions.add((len(samples), rate))
            inputs.append({"path": str(path), "sha256": digest(path),
                           "sampleRate": rate, "samples": len(samples)})
        if len(dimensions) != 1:
            raise ValueError("Source and renders differ in duration or sample rate")

    # The original renderer does not flush its delayed tail. Crop a common
    # source window, rather than fabricating samples or modifying raw renders.
    def aligned_load(path):
        samples, rate = load(path)
        delay = delays[rate]
        return (samples[:-delay] if path.resolve() in source_paths else samples[delay:]), rate

    listening.load = aligned_load
    listening.SEED = secrets.randbits(64)
    source_inventory = BUILD / "launch-qualification-rc3/source-inputs.json"
    sys.argv = [str(module_path), "--renders", str(RENDERS), "--output", str(OUTPUT),
                "--candidate", "suite rc3; source inventory " + digest(source_inventory)]
    status = listening.main()
    if status:
        return status
    (OUTPUT / "KEY-SEED-DO-NOT-OPEN.txt").write_text(str(listening.SEED) + "\n")
    evidence = {
        "status": "prepared-for-human-scoring-not-approved", "publicReleaseApproved": False,
        "rendererSha256": digest(BUILD / "plugins/auto-pitch/AutoPitchRender"),
        "processorLibrarySha256": digest(BUILD / "plugins/auto-pitch/SattariAutoPitch_artefacts/Release/libSattari Auto Pitch_SharedCode.a"),
        "sourceInventorySha256": digest(source_inventory),
        "preparationScriptSha256": digest(Path(__file__)), "levelMatchingScriptSha256": digest(module_path),
        "latencyProbeSourceSha256": digest(Path(__file__).with_name("latency_probe.cpp")),
        "latencyProbeSha256": digest(BUILD / "launch-latency-probe"),
        "reportedLatencyBySampleRate": delays, "inputs": inputs,
        "alignment": "Remove reported delay from processed copies; crop equal-length dry tail. No tail synthesis.",
        "limitations": ["No human scores", "No DAW delay-compensation or realtime verdict", "No commercial reference"],
        "files": {path.name: digest(path) for path in sorted(OUTPUT.iterdir()) if path.is_file()}
    }
    (OUTPUT / "PREPARATION.json").write_text(json.dumps(evidence, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
