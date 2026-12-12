"""Release provenance must reject stale inputs, failed checks and changed artifacts."""
import importlib.util
import json
from pathlib import Path
import plistlib
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import freeze_tuning_candidate as freeze


class CandidateFreezeTests(unittest.TestCase):
    def signature_output(self, developer=True, team="TEAM123", timestamp="Nov 27 2026", runtime=True):
        return "\n".join(["CDHash=abc123", f"TeamIdentifier={team if developer else 'not set'}",
                          "Authority=Developer ID Application: Fixture (TEAM123)" if developer else "Signature=adhoc",
                          "CodeDirectory flags=0x10000(runtime)" if runtime else "CodeDirectory flags=0x0(none)",
                          f"Timestamp={timestamp}"])

    def test_signature_details_require_actual_authority_runtime_timestamp_and_both_slices(self):
        with patch.object(freeze.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, "", self.signature_output())) as run:
            result = freeze.signature_details(Path("Test.component"), True)
            self.assertEqual(set(result), {"arm64", "x86_64"})
            self.assertTrue(any("-R" in call.args[0] for call in run.call_args_list))
            self.assertTrue(all(call.args[0][call.args[0].index("-R") + 1].startswith("=anchor apple")
                                for call in run.call_args_list if "-R" in call.args[0]))
        for output in (self.signature_output(False), self.signature_output(runtime=False),
                       self.signature_output(timestamp="none"), self.signature_output(team="not set"), "no metadata"):
            with self.subTest(output=output), patch.object(freeze.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, "", output)):
                with self.assertRaises(ValueError):
                    freeze.signature_details(Path("Test.component"), True)
        with patch.object(freeze.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, "", self.signature_output(False))):
            self.assertEqual(set(freeze.signature_details(Path("Test.component"))), {"arm64", "x86_64"})

    def test_signing_is_inside_out_with_runtime_timestamp_and_default_never_resigns(self):
        with tempfile.TemporaryDirectory() as directory:
            bundle = Path(directory) / "Test.component"
            library = bundle / "Contents/Frameworks/runtime.dylib"
            library.parent.mkdir(parents=True)
            library.write_bytes(b"dylib")
            with patch.object(freeze.subprocess, "run") as run, patch.object(freeze, "bundle_signature_details", return_value={}) as verify:
                freeze.sign_staged_bundle(bundle)
                run.assert_not_called()
                verify.assert_called_once_with(bundle, False)
                verify.reset_mock()
                freeze.sign_staged_bundle(bundle, "Developer ID Application: Fixture")
                commands = [call.args[0] for call in run.call_args_list]
                self.assertEqual(commands[0][-1], str(library))
                self.assertEqual(commands[1][-1], str(bundle))
                self.assertTrue(all("--timestamp" in command and "runtime" in command for command in commands))
                self.assertIn(str(freeze.ROOT / "packaging/sattari-plugin.entitlements"), commands[1])
                verify.assert_called_once_with(bundle, True)
            with patch.object(freeze.subprocess, "run", side_effect=subprocess.CalledProcessError(1, "codesign")), patch.object(freeze, "bundle_signature_details") as verify:
                with self.assertRaises(subprocess.CalledProcessError):
                    freeze.sign_staged_bundle(bundle, "Developer ID Application: Fixture")
                verify.assert_not_called()

    def stage_fixture(self, root):
        state, build = root / "state", root / "build"
        (state / "checks").mkdir(parents=True)
        build.mkdir()
        (build / "CMakeCache.txt").write_text("fixture")
        product = {"id": "auto-pitch", "target": "AutoPitch", "name": "Test", "version": "1.2.3"}
        for kind, extension in (("AU", ".component"), ("VST3", ".vst3")):
            info = build / "plugins/auto-pitch/AutoPitch_artefacts/Release" / kind / ("Test" + extension) / "Contents/Info.plist"
            info.parent.mkdir(parents=True)
            info.write_bytes(plistlib.dumps({"CFBundleShortVersionString": "1.2.3", "SattariCandidateID": "test.1"}))
        freeze.write_json(state / "source.json", {"candidate": "test.1", "products": [product], "sourceInventorySha256": "source"})
        freeze.write_json(state / "checks/build.json", {"kind": "build", "exitCode": 0,
                         "command": ["cmake", "--build", str(build)], "sourceInventorySha256": "source"})
        return SimpleNamespace(state=state, build_dir=build)

    def test_stage_embeds_then_signs_then_validates_and_records_actual_signature(self):
        for identity in (None, "Developer ID Application: Fixture"):
            with self.subTest(identity=identity), tempfile.TemporaryDirectory() as directory:
                args = self.stage_fixture(Path(directory)); args.sign_identity = identity
                events = []
                def command(argv, **kwargs):
                    events.append(Path(argv[1]).name)
                def signing(bundle, requested):
                    self.assertEqual(requested, identity)
                    events.append("signature")
                    return {"verified": True}
                with patch.object(freeze, "require_unchanged"), patch.object(freeze, "read_cache", return_value={}), patch.object(freeze.subprocess, "run", side_effect=command), patch.object(freeze, "sign_staged_bundle", side_effect=signing):
                    freeze.stage(args)
                self.assertEqual(events, ["bundle_auto_pitch_runtime_deps.sh", "signature", "verify_auto_pitch_bundle.sh"] * 2)
                record = json.loads((args.state / "stage.json").read_text())
                self.assertEqual(record["signing"]["kind"], "Developer ID" if identity else "ad-hoc")
                self.assertEqual(len(record["signing"]["bundles"]), 2)

    def test_failed_stage_signing_never_creates_qualified_stage_record(self):
        with tempfile.TemporaryDirectory() as directory:
            args = self.stage_fixture(Path(directory)); args.sign_identity = "Developer ID Application: Fixture"
            with patch.object(freeze, "require_unchanged"), patch.object(freeze, "read_cache", return_value={}), patch.object(freeze.subprocess, "run"), patch.object(freeze, "sign_staged_bundle", side_effect=ValueError("signing failed")):
                with self.assertRaisesRegex(ValueError, "signing failed"):
                    freeze.stage(args)
            self.assertFalse((args.state / "stage.json").exists())

    def test_freeze_propagates_verified_signing_without_notarization_or_public_approval(self):
        for kind in ("ad-hoc", "Developer ID"):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                source, state, output = root / "source", root / "state", root / "out"
                source.mkdir(); state.mkdir()
                (source / "stub.cpp").write_text("source")
                for name in ("LICENSE", "LICENSING.md", "third_party/onnxruntime-osx-universal2-1.22.0/LICENSE", "third_party/onnxruntime-osx-universal2-1.22.0/ThirdPartyNotices.txt"):
                    path = source / name; path.parent.mkdir(parents=True, exist_ok=True); path.write_text("notice")
                product = {"name": "Test", "version": "1.2.3"}
                files = freeze.inventory(source, ("stub.cpp",))
                snapshot = {"candidate": "test.1", "products": [product], "files": files, "sourceBaseCommit": "fixture", "sourceInventorySha256": freeze.json_digest(files)}
                freeze.write_json(state / "source.json", snapshot)
                check, _, _ = self.make_check(state)
                check["sourceInventorySha256"] = snapshot["sourceInventorySha256"]
                freeze.write_json(state / "checks/core.json", check)
                details = {"verified": True}
                signatures = {}
                for fmt, extension in (("AU", ".component"), ("VST3", ".vst3")):
                    path = state / "bundles" / fmt / ("Test" + extension)
                    path.mkdir(parents=True); (path / "binary").write_bytes(b"fixture")
                    signatures[fmt + "/Test" + extension] = details
                freeze.write_json(state / "stage.json", {"sourceInventorySha256": snapshot["sourceInventorySha256"], "bundleFiles": freeze.inventory(state / "bundles", (".",)), "signing": {"kind": kind, "bundles": signatures}})
                (state / "CMakeCache.txt").write_text("fixture")
                args = SimpleNamespace(state=state, output_dir=output, require_check=["core"])
                with patch.object(freeze, "ROOT", source), patch.object(freeze, "SOURCE_PATHS", ("stub.cpp",)), patch.object(freeze, "DEPENDENCY_NOTICES", ()), patch.object(freeze, "bundle_signature_details", return_value=details) as verify:
                    freeze.freeze(args)
                    self.assertTrue(all(call.args[1] == (kind == "Developer ID") for call in verify.call_args_list))
                package = output / "Sattari-Tuning-macos-universal-test.1"
                manifest = json.loads((package / "manifest.json").read_text())
                self.assertEqual(manifest["signature"], kind)
                self.assertFalse(manifest["notarized"])
                self.assertFalse(manifest["publicReleaseApproved"])
                self.assertIn(kind + " signed, not notarized", (package / "README.txt").read_text())

    def test_inventory_includes_untracked_source_and_preserves_local_symlinks(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "src").mkdir()
            (root / "src/untracked.cpp").write_text("new DSP\n")
            (root / "src/alias.cpp").symlink_to("untracked.cpp")
            files = freeze.inventory(root, ("src",))
            self.assertEqual(set(files), {"src/untracked.cpp", "src/alias.cpp"})
            self.assertEqual(files["src/alias.cpp"]["symlink"], "untracked.cpp")

    def test_inventory_rejects_external_source_symlinks(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "src").mkdir()
            (root / "outside.cpp").write_text("not captured\n")
            (root / "src/link.cpp").symlink_to(root / "outside.cpp")
            with self.assertRaises(ValueError):
                freeze.inventory(root / "src", (".",))

    def test_source_edit_after_prepare_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "processor.cpp").write_text("before\n")
            state = {"files": freeze.inventory(root, ("processor.cpp",))}
            with patch.object(freeze, "ROOT", root), patch.object(freeze, "SOURCE_PATHS", ("processor.cpp",)):
                freeze.require_unchanged(state)
                (root / "processor.cpp").write_text("after\n")
                with self.assertRaises(ValueError):
                    freeze.require_unchanged(state)

    def test_symlink_to_existing_but_unsnapshotted_source_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "src").mkdir()
            (root / "omitted.cpp").write_text("outside selected roots\n")
            (root / "src/link.cpp").symlink_to("../omitted.cpp")
            with self.assertRaises(ValueError):
                freeze.inventory(root, ("src",))

    def make_check(self, root):
        (root / "checks").mkdir()
        executable = root / "contract"
        executable.write_bytes(b"tested executable")
        log = root / "checks/core.log"
        log.write_text("PASS\n")
        check = {"label": "core", "kind": "test", "exitCode": 0,
                 "sourceInventorySha256": "source-hash", "logSha256": freeze.digest(log),
                 "artifacts": freeze.artifact_hashes([executable])}
        freeze.write_json(root / "checks/core.json", check)
        return check, executable, log

    def test_failed_check_is_rejected_even_when_other_checks_pass(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            check, _, _ = self.make_check(root)
            check["exitCode"] = 1
            freeze.write_json(root / "checks/core.json", check)
            with self.assertRaises(ValueError):
                freeze.verify_checks(root, {"sourceInventorySha256": "source-hash"}, ["core"])

    def test_rebuilt_binary_invalidates_earlier_pass(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            _, executable, _ = self.make_check(root)
            state = {"sourceInventorySha256": "source-hash"}
            self.assertEqual(len(freeze.verify_checks(root, state, ["core"])), 1)
            executable.write_bytes(b"rebuilt executable")
            with self.assertRaises(ValueError):
                freeze.verify_checks(root, state, ["core"])

    def test_missing_required_check_and_changed_log_are_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            _, _, log = self.make_check(root)
            state = {"sourceInventorySha256": "source-hash"}
            with self.assertRaises(ValueError):
                freeze.verify_checks(root, state, ["core", "poly"])
            log.write_text("edited result\n")
            with self.assertRaises(ValueError):
                freeze.verify_checks(root, state, ["core"])


if __name__ == "__main__":
    unittest.main()
