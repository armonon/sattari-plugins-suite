#!/usr/bin/env python3
"""Freeze the exact local Auto Pitch/POLY candidate without installing or publishing it.

The prepare/record/stage/freeze sequence ties current dirty and untracked source,
the build, executable checks and the final portable bundles to one source hash.
Missing listening or DAW approval always remains explicitly open.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import plistlib
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import uuid

from qualify_suite import DEPENDENCY_NOTICES

ROOT = Path(__file__).resolve().parents[1]
SOURCE_PATHS = ("CMakeLists.txt", "cmake", "core", "plugins", "assets", "config",
                "scripts", "packaging", "validation/golden", "validation/schemas",
                "third_party/JUCE", "third_party/rubberband", "third_party/ARA_SDK",
                "third_party/onnxruntime-osx-universal2-1.22.0",
                "docs/tuning-candidate-2026-11-26.md", "docs/tuning-candidate-2026-12-04.md",
                "docs/alpha",
                "LICENSE", "LICENSING.md")
PRODUCTS = (("auto-pitch", "SattariAutoPitch", "Sattari Auto Pitch"),
            ("poly", "SattariPoly", "POLY"))
IGNORED = {".git", ".DS_Store", "__pycache__", ".build", "build", ".pytest_cache"}


def digest(path):
    h = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def json_digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n")


def inventory(root, paths):
    """Include untracked/ignored build inputs, file modes and local symlinks."""
    result = {}
    for relative in paths:
        source = root / relative
        if not source.exists():
            raise ValueError(f"Missing source input: {relative}")
        for path in sorted(source.rglob("*") if source.is_dir() else [source]):
            name = path.relative_to(root)
            if any(part in IGNORED for part in name.parts):
                continue
            mode = stat.S_IMODE(path.lstat().st_mode)
            if path.is_symlink():
                try:
                    path.resolve(strict=True).relative_to(root.resolve())
                except (ValueError, FileNotFoundError) as error:
                    raise ValueError(f"Source symlink escapes snapshot or is broken: {name}") from error
                result[name.as_posix()] = {"symlink": os.readlink(path), "mode": mode}
            elif path.is_file():
                result[name.as_posix()] = {"sha256": digest(path), "mode": mode, "size": path.stat().st_size}
    for name, entry in result.items():
        if "symlink" not in entry:
            continue
        target = (root / name).resolve().relative_to(root.resolve()).as_posix()
        if target not in result and not any(k.startswith(target + "/") for k in result):
            raise ValueError(f"Source symlink target is outside the archived scope: {name}")
    return result


def load_state(directory):
    return json.loads((directory / "source.json").read_text())


def require_unchanged(state):
    current = inventory(ROOT, SOURCE_PATHS)
    if current != state["files"]:
        changed = sorted(k for k in current.keys() | state["files"].keys()
                         if current.get(k) != state["files"].get(k))
        raise ValueError("Source changed after prepare; use a fresh preparation/build: " + ", ".join(changed[:12]))


def candidate():
    cmake = (ROOT / "cmake/SattariTuningCandidate.cmake").read_text()
    identifier = re.search(r'set\(SATTARI_TUNING_CANDIDATE_ID "([A-Za-z0-9.-]+)"\)', cmake).group(1)
    catalog = {p["id"]: p for p in json.loads((ROOT / "config/products.json").read_text())["products"]}
    products = []
    for slug, target, name in PRODUCTS:
        cml = (ROOT / "plugins" / slug / "CMakeLists.txt").read_text()
        version = re.search(r"project\([^)]*\bVERSION\s+(\d+\.\d+\.\d+)\)", cml).group(1)
        if catalog[slug].get("candidateId") != identifier or catalog[slug].get("binaryVersion") != version:
            raise ValueError(f"Catalog candidate identity differs from native configuration: {slug}")
        products.append({"id": slug, "target": target, "name": name, "version": version})
    return identifier, products


def read_cache(build):
    result = {}
    for line in (build / "CMakeCache.txt").read_text().splitlines():
        if line and not line.startswith(("#", "//")) and ":" in line and "=" in line:
            key, value = line.split("=", 1)
            result[key.split(":", 1)[0]] = value
    required = {"SATTARI_COPY_PLUGINS_AFTER_BUILD": "OFF", "SATTARI_INCLUDE_STEMDECK": "OFF",
                "SATTARI_USE_ONNX": "ON", "SATTARI_REQUIRE_ONNX": "ON", "BUILD_TESTING": "ON",
                "SATTARI_USE_RUBBERBAND": "ON", "SATTARI_AUTOPITCH_PRINT_ENGINE": "RUBBERBAND",
                "SATTARI_USE_ELASTIQUE": "OFF", "SATTARI_USE_SIGNALSMITH": "OFF",
                "SATTARI_AUTOPITCH_ENABLE_AAX": "OFF", "CMAKE_OSX_DEPLOYMENT_TARGET": "13.3"}
    wrong = [k for k, v in required.items() if result.get(k) != v]
    if wrong:
        raise ValueError("Candidate configuration differs: " + ", ".join(wrong))
    source_directory = Path(result.get("CMAKE_HOME_DIRECTORY", "")).resolve()
    if source_directory not in (ROOT, ROOT / "packaging/tuning-candidate"):
        raise ValueError("Use the root-suite or focused tuning-candidate build directory")
    if set(result.get("CMAKE_OSX_ARCHITECTURES", "").split(";")) != {"arm64", "x86_64"}:
        raise ValueError("The frozen Mac candidate requires arm64 and x86_64")
    if result.get("CMAKE_BUILD_TYPE") != "Release" and "Release" not in result.get("CMAKE_CONFIGURATION_TYPES", "").split(";"):
        raise ValueError("Release configuration required")
    sdk = ROOT / "third_party/onnxruntime-osx-universal2-1.22.0"
    if Path(result.get("ONNXRUNTIME_INCLUDE_DIR", "")).resolve() != (sdk / "include").resolve():
        raise ValueError("Use the snapshotted ONNX Runtime SDK")
    if Path(result.get("ONNXRUNTIME_LIB", "")).resolve() != (sdk / "lib/libonnxruntime.1.22.0.dylib").resolve():
        raise ValueError("Use the snapshotted ONNX Runtime library")
    return result


def prepare(args):
    if args.state.exists():
        raise ValueError(f"Refusing to overwrite preparation: {args.state}")
    identifier, products = candidate()
    files = inventory(ROOT, SOURCE_PATHS)
    args.state.mkdir(parents=True)
    (args.state / "checks").mkdir()
    state = {"schemaVersion": 1, "candidate": identifier, "products": products,
             "preparedUtc": datetime.now(timezone.utc).isoformat(), "files": files,
             "sourceInventorySha256": json_digest(files),
             "sourceBaseCommit": subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
             "sourceWorkingTree": subprocess.check_output(["git", "status", "--porcelain=v1"], cwd=ROOT, text=True),
             "sourceScope": list(SOURCE_PATHS)}
    write_json(args.state / "source.json", state)
    print(f"Prepared {identifier}: {len(files)} source/dependency inputs, {sum(f.get('size', 0) for f in files.values()) / 1048576:.1f} MiB")


def artifact_hashes(paths):
    result = {}
    for path in paths:
        path = path.resolve()
        if not path.exists():
            raise ValueError(f"Missing tested artifact: {path}")
        if path.is_dir():
            result[str(path)] = inventory(path, (".",))
        else:
            result[str(path)] = {"sha256": digest(path)}
    return result


def record(args):
    state = load_state(args.state)
    require_unchanged(state)
    if not re.fullmatch(r"[A-Za-z0-9_.-]+", args.label):
        raise ValueError("Check labels may contain letters, numbers, dot, dash and underscore")
    record_path = args.state / "checks" / (args.label + ".json")
    log_path = record_path.with_suffix(".log")
    if record_path.exists() or log_path.exists():
        raise ValueError("Check label already exists; preserve evidence and use a new label")
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        raise ValueError("Supply a command after --")
    if args.kind == "test" and not args.artifact:
        raise ValueError("Test checks must identify the tested executable/bundle with --artifact")
    before = artifact_hashes(args.artifact)
    environment = dict(os.environ, SATTARI_SESSION_ID="tuning-freeze-" + uuid.uuid4().hex)
    started = datetime.now(timezone.utc).isoformat()
    with log_path.open("w") as log:
        completed = subprocess.run(command, cwd=ROOT, env=environment, stdout=log, stderr=subprocess.STDOUT)
    require_unchanged(state)
    if args.kind == "test" and artifact_hashes(args.artifact) != before:
        raise ValueError("Test changed its tested artifact; result cannot qualify that artifact")
    result = {"label": args.label, "kind": args.kind, "command": command, "startedUtc": started,
              "finishedUtc": datetime.now(timezone.utc).isoformat(), "exitCode": completed.returncode,
              "hostArchitecture": platform.machine(),
              "executionArchitecture": args.execution_architecture or platform.machine(),
              "sourceInventorySha256": state["sourceInventorySha256"], "artifacts": before,
              "logSha256": digest(log_path)}
    write_json(record_path, result)
    print(f"{args.label}: exit {completed.returncode}; {log_path}")
    return completed.returncode


def signature_details(path, developer_id=False):
    """Verify each architecture; signing intent alone is never provenance."""
    subprocess.run(["codesign", "--verify", "--deep", "--strict", str(path)], check=True)
    if developer_id:
        # '=' selects inline requirement text; otherwise codesign treats it as
        # a filename, even when passed as a separate structured argv element.
        requirement = "=anchor apple generic and certificate leaf[field.1.2.840.113635.100.6.1.13] exists"
        subprocess.run(["codesign", "--verify", "--strict", "-R", requirement, str(path)], check=True)
    slices = {}
    for architecture in ("arm64", "x86_64"):
        result = subprocess.run(["codesign", "--display", "--verbose=4", "--arch", architecture,
                                 str(path)], check=True, capture_output=True, text=True)
        lines = (result.stdout + result.stderr).splitlines()
        def value(key):
            return next((line.split("=", 1)[1] for line in lines if line.startswith(key + "=")), None)
        authorities = [line.split("=", 1)[1] for line in lines if line.startswith("Authority=")]
        runtime = any("flags=" in line and "(runtime)" in line for line in lines)
        details = {"authorities": authorities, "teamIdentifier": value("TeamIdentifier"),
                   "runtime": runtime, "timestamp": value("Timestamp"), "cdHash": value("CDHash")}
        if not details["cdHash"]:
            raise ValueError(f"Missing signature identity for {architecture}: {path}")
        if developer_id:
            if (not authorities or not authorities[0].startswith("Developer ID Application:")
                    or details["teamIdentifier"] in (None, "not set") or not runtime
                    or details["timestamp"] in (None, "none")):
                raise ValueError(f"Developer ID/runtime/timestamp verification failed for {architecture}: {path}")
        elif value("Signature") != "adhoc":
            raise ValueError(f"Default candidate must have an explicit ad-hoc signature: {path}")
        slices[architecture] = details
    if developer_id and len({d["teamIdentifier"] for d in slices.values()}) != 1:
        raise ValueError(f"Signing team differs across architectures: {path}")
    return slices


def bundle_signature_details(bundle, developer_id=False):
    nested = sorted(p for p in (bundle / "Contents/Frameworks").rglob("*.dylib") if not p.is_symlink())
    result = {"slices": signature_details(bundle, developer_id), "nested": {}}
    for library in nested:
        result["nested"][library.relative_to(bundle).as_posix()] = signature_details(library, developer_id)
    if developer_id:
        teams = {d["teamIdentifier"] for d in result["slices"].values()}
        teams.update(d["teamIdentifier"] for slices in result["nested"].values() for d in slices.values())
        if len(teams) != 1:
            raise ValueError(f"Embedded code does not share the bundle's signing team: {bundle}")
    return result


def sign_staged_bundle(bundle, identity=None):
    """Runtime embedding is finished before this call; validators follow it."""
    nested = sorted(p for p in (bundle / "Contents/Frameworks").rglob("*.dylib") if not p.is_symlink())
    if identity:
        if identity == "-":
            raise ValueError("Omit --sign-identity for ad-hoc staging; specify a Developer ID Application identity")
        command = ["codesign", "--force", "--sign", identity, "--options", "runtime", "--timestamp"]
        for library in nested:
            subprocess.run([*command, str(library)], check=True)
        subprocess.run([*command, "--entitlements", str(ROOT / "packaging/sattari-plugin.entitlements"),
                        str(bundle)], check=True)
    return bundle_signature_details(bundle, bool(identity))


def stage(args):
    state = load_state(args.state)
    require_unchanged(state)
    cache = read_cache(args.build_dir)
    destination = args.state / "bundles"
    if destination.exists():
        raise ValueError("Staged bundles already exist; never replace a candidate after testing")
    builds = [json.loads(p.read_text()) for p in (args.state / "checks").glob("*.json")]
    def matches_build(check):
        command = check.get("command", [])
        return (check["kind"] == "build" and check["exitCode"] == 0
                and len(command) >= 3 and Path(command[0]).name == "cmake"
                and command[1] == "--build"
                and Path(command[2]).resolve() == args.build_dir.resolve()
                and check["sourceInventorySha256"] == state["sourceInventorySha256"])
    if not any(matches_build(r) for r in builds):
        raise ValueError("Record a successful build against the prepared sources before staging")
    identity = getattr(args, "sign_identity", None)
    if identity == "-":
        raise ValueError("Omit --sign-identity for the unchanged ad-hoc default")
    signing = {"kind": "Developer ID" if identity else "ad-hoc", "identityRequested": identity, "bundles": {}}
    destination.mkdir()
    for product in state["products"]:
        for kind, extension in (("AU", ".component"), ("VST3", ".vst3")):
            src = args.build_dir / "plugins" / product["id"] / (product["target"] + "_artefacts") / "Release" / kind / (product["name"] + extension)
            dst = destination / kind / src.name
            shutil.copytree(src, dst, symlinks=True)
            info = plistlib.loads((dst / "Contents/Info.plist").read_bytes())
            if info.get("CFBundleShortVersionString") != product["version"] or info.get("SattariCandidateID") != state["candidate"]:
                raise ValueError(f"Stale or unidentifiable bundle: {dst}")
            subprocess.run(["bash", str(ROOT / "scripts/bundle_auto_pitch_runtime_deps.sh"), str(dst)], check=True)
            signing["bundles"][dst.relative_to(destination).as_posix()] = sign_staged_bundle(dst, identity)
            subprocess.run(["bash", str(ROOT / "scripts/verify_auto_pitch_bundle.sh"), str(dst)], check=True)
    require_unchanged(state)
    shutil.copy2(args.build_dir / "CMakeCache.txt", args.state / "CMakeCache.txt")
    write_json(args.state / "stage.json", {"buildDir": str(args.build_dir.resolve()), "cache": cache,
               "sourceInventorySha256": state["sourceInventorySha256"],
               "bundleFiles": inventory(destination, (".",)), "signing": signing})
    print(f"Staged portable, {signing['kind']} signed bundles in {destination}; run validators on these exact files")


def verify_checks(state_dir, state, required):
    records = []
    for path in sorted((state_dir / "checks").glob("*.json")):
        check = json.loads(path.read_text())
        if check["sourceInventorySha256"] != state["sourceInventorySha256"] or check["exitCode"] != 0:
            raise ValueError(f"Failed or different-source check: {path}")
        if digest(path.with_suffix(".log")) != check["logSha256"]:
            raise ValueError(f"Check log changed: {path}")
        if artifact_hashes([Path(p) for p in check["artifacts"]]) != check["artifacts"]:
            raise ValueError(f"Tested artifact changed: {path}")
        records.append(check)
    missing = set(required) - {r["label"] for r in records if r["kind"] == "test"}
    if missing:
        raise ValueError(f"Required candidate checks missing: {sorted(missing)}")
    return records


def freeze(args):
    state = load_state(args.state)
    require_unchanged(state)
    records = verify_checks(args.state, state, args.require_check)
    staged = json.loads((args.state / "stage.json").read_text())
    signing = staged.get("signing", {"kind": "ad-hoc"})
    if signing["kind"] not in ("ad-hoc", "Developer ID"):
        raise ValueError("Unknown staged signature provenance")
    if staged["sourceInventorySha256"] != state["sourceInventorySha256"]:
        raise ValueError("Staged bundles belong to different sources")
    if inventory(args.state / "bundles", (".",)) != staged["bundleFiles"]:
        raise ValueError("Staged bundle changed after staging; requalify a new candidate")
    if "signing" in staged:
        expected_paths = {kind + "/" + product["name"] + extension
                          for product in state["products"]
                          for kind, extension in (("AU", ".component"), ("VST3", ".vst3"))}
        if set(signing.get("bundles", {})) != expected_paths:
            raise ValueError("Incomplete staged signature provenance")
        for relative, details in signing["bundles"].items():
            if bundle_signature_details(args.state / "bundles" / relative,
                                        signing["kind"] == "Developer ID") != details:
                raise ValueError("Staged signature provenance changed: " + relative)
    args.output_dir.mkdir(parents=True, exist_ok=True)
    name = "Sattari-Tuning-macos-universal-" + state["candidate"]
    destination = args.output_dir / name
    archive = args.output_dir / (name + ".tar.gz")
    if destination.exists() or archive.exists():
        raise ValueError("Candidate already frozen; never overwrite its identity")
    with tempfile.TemporaryDirectory(prefix=".tuning-freeze-", dir=args.output_dir) as temporary:
        package = Path(temporary) / name
        shutil.copytree(args.state / "bundles", package)
        if inventory(package, (".",)) != staged["bundleFiles"]:
            raise ValueError("Bundle changed while copying; candidate was not frozen")
        shutil.copytree(args.state / "checks", package / "Validation")
        for filename in ("source.json", "stage.json", "CMakeCache.txt"):
            shutil.copy2(args.state / filename, package / "Validation" / filename)
        # Preserve the actual tested native executables without rewriting their
        # install names/signatures after the check. Bundles are already present.
        test_binaries = {}
        macho_magic = {b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe", b"\xca\xfe\xba\xbe", b"\xca\xfe\xba\xbf"}
        for record in records:
            if record["kind"] != "test":
                continue
            for original in record["artifacts"]:
                binary = Path(original)
                if not binary.is_file() or original in test_binaries:
                    continue
                with binary.open("rb") as stream:
                    if stream.read(4) not in macho_magic:
                        continue
                relative = "TestBinaries/" + record["label"] + "-" + binary.name
                copied = package / relative
                copied.parent.mkdir(exist_ok=True)
                shutil.copy2(binary, copied)
                test_binaries[original] = {"path": relative, "sha256": digest(copied)}
        if test_binaries:
            write_json(package / "Validation/test-binaries.json", test_binaries)
        with tarfile.open(package / "source-snapshot.tar.gz", "w:gz", dereference=False) as snapshot:
            for relative in state["files"]:
                snapshot.add(ROOT / relative, arcname=relative, recursive=False)
        require_unchanged(state)
        notices = package / "Notices"
        notices.mkdir()
        for relative, filename in DEPENDENCY_NOTICES:
            shutil.copy2(ROOT / relative, notices / filename)
        sdk = ROOT / "third_party/onnxruntime-osx-universal2-1.22.0"
        for filename in ("LICENSE", "ThirdPartyNotices.txt"):
            shutil.copy2(sdk / filename, notices / ("ONNXRuntime-" + filename))
        for filename in ("LICENSE", "LICENSING.md"):
            shutil.copy2(ROOT / filename, package / filename)
        (package / "README.txt").write_text(
            f"Sattari tuning candidate {state['candidate']}\n"
            + "\n".join(f"{p['name']} {p['version']}" for p in state["products"])
            + "\n\nINTERNAL CANDIDATE — NOT PUBLIC-RELEASE APPROVAL\n"
            f"Universal AU/VST3, macOS13.3+, embedded ONNX1.22.0; {signing['kind']} signed, not notarized.\n"
            "This package does not install or replace plugins automatically.\n"
            "Neural Pitch correction is disabled in this candidate; YIN correction remains active\n"
            "and saved neural settings are retained. POLY starts in polyphonic mode.\n"
            "Choose fixed transpose settings while stopped, then restart playback for host\n"
            "delay compensation. Continuous transpose automation timing is not qualified.\n"
            "MIDI input is enabled in both wrappers; named-DAW AU MIDI routing still needs\n"
            "acceptance with the preserved aufx identity. See the exact wrapper probe scope.\n"
            "Real-material listening, named-DAW/device acceptance, clean installation/update,\n"
            "licensing review and final distribution trust remain open. See Validation for\n"
            "the exact executed checks, artifacts, commands and source hashes.\n\n"
            "source-snapshot.tar.gz contains local dirty/untracked inputs and pinned SDK files.\n"
            "Extract into a new directory; configure packaging/tuning-candidate (or the root\n"
            "for root-suite test builds) with the recorded CMake options,\n"
            "replacing absolute source/build/SDK paths with that directory. Build the AutoPitch\n"
            "and Poly AU/VST3 targets plus the recorded contract targets. No Git checkout,\n"
            "unrecorded patch application or dependency download is needed. The ONNX SDK is\n"
            "prebuilt; this archive is build provenance, not a legal source-compliance verdict.\n")
        manifest = {"schemaVersion": 1, "candidate": state["candidate"], "products": state["products"],
                    "createdUtc": datetime.now(timezone.utc).isoformat(), "publicReleaseApproved": False,
                    "signature": signing["kind"], "signing": signing, "notarized": False,
                    "sourceInventorySha256": state["sourceInventorySha256"],
                    "sourceBaseCommit": state["sourceBaseCommit"],
                    "checks": [{"label": r["label"], "exitCode": r["exitCode"]} for r in records],
                    "files": inventory(package, (".",))}
        write_json(package / "manifest.json", manifest)
        require_unchanged(state)
        verify_checks(args.state, state, args.require_check)
        shutil.move(str(package), destination)
    with tarfile.open(archive, "w:gz", dereference=False) as output:
        output.add(destination, arcname=name)
    checksum = digest(archive)
    archive.with_suffix(archive.suffix + ".sha256").write_text(f"{checksum}  {archive.name}\n")
    print(json.dumps({"candidate": str(destination), "archive": str(archive), "sha256": checksum}, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="operation", required=True)
    for name in ("prepare", "record", "stage", "freeze"):
        sub = commands.add_parser(name)
        sub.add_argument("--state", type=Path, required=True)
        sub.set_defaults(function=globals()[name])
        if name == "record":
            sub.add_argument("--label", required=True)
            sub.add_argument("--kind", choices=("build", "test"), default="test")
            sub.add_argument("--artifact", type=Path, action="append", default=[])
            sub.add_argument("--execution-architecture", choices=("arm64", "x86_64", "not-applicable"))
            sub.add_argument("command", nargs=argparse.REMAINDER)
        elif name == "stage":
            sub.add_argument("--build-dir", type=Path, required=True)
            sub.add_argument("--sign-identity", help="Optional Developer ID Application identity/hash; default stays ad-hoc")
        elif name == "freeze":
            sub.add_argument("--output-dir", type=Path, required=True)
            sub.add_argument("--require-check", action="append", required=True)
    args = parser.parse_args()
    try:
        return args.function(args) or 0
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        print(str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
