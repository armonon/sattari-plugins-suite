import ctypes
import importlib.util
import json
import os
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("tuning_transaction", ROOT / "scripts/tuning_plugin_transaction.py")
tx = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tx)


@unittest.skipUnless(sys.platform == "darwin", "Real macOS xattrs/ditto/exclusive renames required")
class TransactionTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.base = Path(self.temp.name).resolve()
        self.home = self.base / "home"
        self.repo = self.base / "repo"
        self.repo.mkdir()
        self.stage = self.base / "staged"
        self.directory = self.base / "durable-backups/run1"
        self.plugins = self.home / "Library/Audio/Plug-Ins"
        self.host_guard = lambda: None
        for index, (fmt, folder, name) in enumerate(tx.BUNDLES):
            self.bundle(self.stage / fmt / name, b"candidate" + bytes([index]), "test.1")
            if index != 3:  # Installation must remove a newly introduced fourth bundle on restore.
                self.bundle(self.plugins / folder / name, b"original" + bytes([index]), "old")
        self.originals = {fmt + "/" + name: tx.inventory(self.plugins / folder / name)
                          for fmt, folder, name in tx.BUNDLES}

    def tearDown(self):
        self.temp.cleanup()

    def bundle(self, path, contents, candidate):
        (path / "Contents/MacOS").mkdir(parents=True)
        binary = path / "Contents/MacOS/Test"
        binary.write_bytes(contents)
        binary.chmod(0o751)
        (path / "Contents/alias").symlink_to("MacOS/Test")
        (path / "Contents/Info.plist").write_bytes(plistlib.dumps({
            "SattariCandidateID": candidate, "CFBundleShortVersionString": "0.1.0"}))
        setting = tx.native().setxattr
        setting.argtypes = (ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p,
                            ctypes.c_size_t, ctypes.c_uint32, ctypes.c_int)
        setting.restype = ctypes.c_int
        for target in (path, binary):
            value = b"metadata\x00\xff" + contents
            result = setting(os.fsencode(target), b"com.sattari.transaction-test", value, len(value), 0, 1)
            self.assertEqual(result, 0, ctypes.get_errno())
        subprocess.run(["/bin/chmod", "+a", "everyone allow read", str(binary)], check=True)

    def transaction(self, directory=None):
        return tx.Transaction(directory or self.directory, home=self.home,
                              repository=self.repo, host_check=self.host_guard)

    def prepare(self):
        with self.transaction() as t:
            t.prepare(self.stage, "test.1")

    def assert_originals(self):
        for fmt, folder, name in tx.BUNDLES:
            self.assertEqual(tx.inventory(self.plugins / folder / name), self.originals[fmt + "/" + name])

    def test_real_metadata_roundtrip_keeps_external_backups_and_removes_new_bundle(self):
        self.prepare()
        with self.transaction() as t:
            t.install()
            self.assertTrue(all(i["matchesCandidate"] for i in t.status()["items"]))
            t.restore()
            self.assertTrue(all(i["matchesOriginal"] for i in t.status()["items"]))
            t.restore()  # Idempotent, including a previously absent bundle.
        self.assert_originals()
        for fmt, _, name in tx.BUNDLES:
            self.assertEqual(tx.inventory(self.directory / "originals" / fmt / name), self.originals[fmt + "/" + name])
        self.assertTrue((self.directory / "transaction.json").exists())
        self.assertFalse((self.plugins / ".sattari-tuning-active.json").exists())

    def test_hosts_open_prevents_prepare_and_replacement_without_killing(self):
        self.host_guard = lambda: (_ for _ in ()).throw(ValueError("host open"))
        with self.transaction() as t, self.assertRaisesRegex(ValueError, "host open"):
            t.prepare(self.stage, "test.1")
        self.assertFalse(self.directory.exists())
        self.assert_originals()
        self.host_guard = lambda: None
        self.prepare()
        self.host_guard = lambda: (_ for _ in ()).throw(ValueError("host open"))
        with self.transaction() as t, self.assertRaisesRegex(ValueError, "host open"):
            t.install()
        self.assert_originals()

    def test_candidate_changed_after_backup_is_rejected_before_any_replacement(self):
        self.prepare()
        (self.stage / "VST3/POLY.vst3/Contents/MacOS/Test").write_bytes(b"different candidate")
        with self.transaction() as t, self.assertRaisesRegex(ValueError, "Candidate changed"):
            t.install()
        self.assert_originals()

    def test_installed_user_change_before_install_is_preserved(self):
        self.prepare()
        changed = self.plugins / "Components/POLY.component/Contents/MacOS/Test"
        changed.write_bytes(b"new user install")
        with self.transaction() as t, self.assertRaisesRegex(ValueError, "changed outside"):
            t.install()
        self.assertEqual(changed.read_bytes(), b"new user install")
        self.assertFalse((self.plugins / "VST3/POLY.vst3").exists())

    def test_restore_refuses_new_user_changes_and_keeps_backups(self):
        self.prepare()
        with self.transaction() as t:
            t.install()
            changed = self.plugins / "Components/POLY.component/Contents/MacOS/Test"
            changed.write_bytes(b"user modified after testing")
            with self.assertRaisesRegex(ValueError, "changed outside"):
                t.restore()
        self.assertEqual(changed.read_bytes(), b"user modified after testing")
        self.assertEqual(tx.inventory(self.directory / "originals/AU/POLY.component"), self.originals["AU/POLY.component"])

    def test_acl_only_user_change_is_not_overwritten_on_restore(self):
        self.prepare()
        with self.transaction() as t:
            t.install()
            target = self.plugins / "Components/POLY.component/Contents/MacOS/Test"
            before = tx.inventory(target)
            subprocess.run(["/bin/chmod", "+a", "everyone allow execute", str(target)], check=True)
            after = tx.inventory(target)
            self.assertNotEqual(before["."]["acl"], after["."]["acl"])
            self.assertEqual(before["."]["sha256"], after["."]["sha256"])
            self.assertEqual(before["."]["mode"], after["."]["mode"])
            with self.assertRaisesRegex(ValueError, "changed outside"):
                t.restore()
            self.assertEqual(tx.inventory(target), after)

    def test_completed_restore_does_not_overwrite_later_user_candidate_reinstall(self):
        self.prepare()
        with self.transaction() as t:
            t.install(); t.restore()
            item = t.data["items"][3]  # originally absent
            tx.copy_verified(self.stage / item["bundle"], t.target(item), item["candidate"])
            with self.assertRaisesRegex(ValueError, "changed outside"):
                t.restore()
            self.assertEqual(tx.inventory(t.target(item)), item["candidate"])

    def test_corrupt_backup_blocks_restoration_before_any_replacement(self):
        self.prepare()
        with self.transaction() as t:
            t.install()
            installed = {i["bundle"]: tx.inventory(t.target(i)) for i in t.data["items"]}
            (self.directory / "originals/AU/POLY.component/Contents/MacOS/Test").write_bytes(b"corrupt")
            with self.assertRaisesRegex(ValueError, "Backup failed"):
                t.restore()
            self.assertEqual(installed, {i["bundle"]: tx.inventory(t.target(i)) for i in t.data["items"]})

    def fail_second_rename(self):
        original = tx.rename_exclusive
        calls = 0
        def renamed(a, b):
            nonlocal calls
            calls += 1
            if calls == 2:
                raise OSError("simulated process interruption")
            return original(a, b)
        return renamed

    def test_interruption_between_install_renames_restores_from_durable_backup(self):
        self.prepare()
        with self.transaction() as t:
            with patch.object(tx, "rename_exclusive", side_effect=self.fail_second_rename()), self.assertRaises(OSError):
                t.install()
        self.assertFalse((self.plugins / "Components/Sattari Auto Pitch.component").exists())
        with self.transaction() as t:
            t.restore()
        self.assert_originals()

    def test_interrupted_install_can_resume_without_overwriting_scratch(self):
        self.prepare()
        with self.transaction() as t:
            with patch.object(tx, "rename_exclusive", side_effect=self.fail_second_rename()), self.assertRaises(OSError):
                t.install()
        with self.transaction() as t:
            t.install()
            self.assertTrue(all(i["matchesCandidate"] for i in t.status()["items"]))
            t.restore()
        self.assert_originals()

    def test_interrupted_restore_can_resume_without_losing_originals(self):
        self.prepare()
        with self.transaction() as t:
            t.install()
            with patch.object(tx, "rename_exclusive", side_effect=self.fail_second_rename()), self.assertRaises(OSError):
                t.restore()
        with self.transaction() as t:
            t.restore()
        self.assert_originals()

    def test_wrong_candidate_identity_and_escaping_candidate_link_are_rejected(self):
        with self.transaction() as t, self.assertRaisesRegex(ValueError, "candidate identity"):
            t.prepare(self.stage, "wrong")
        self.assertFalse(self.directory.exists())
        (self.stage / "AU/POLY.component/escape").symlink_to(self.repo)
        with self.transaction() as t, self.assertRaises(ValueError):
            t.prepare(self.stage, "test.1")
        self.assert_originals()

    def test_forbidden_destinations_and_symlinked_install_ancestors_are_rejected(self):
        for bad in (self.repo / "deliverables/backups", self.plugins / "backups",
                    Path("/Library/Audio/Plug-Ins/transaction"), self.home):
            with self.subTest(path=bad), self.assertRaises(ValueError):
                self.transaction(bad)
        components = self.plugins / "Components"
        components.rename(self.base / "redirect")
        components.symlink_to(self.base / "redirect")
        with self.transaction() as t, self.assertRaisesRegex(ValueError, "symlinked"):
            t.prepare(self.stage, "test.1")

    def test_manifest_cannot_redirect_to_system_or_unrelated_bundles(self):
        self.prepare()
        manifest = self.directory / "transaction.json"
        value = json.loads(manifest.read_text())
        value["items"][0]["bundle"] = "../../Library/Audio/Plug-Ins/Components/Other.component"
        manifest.write_text(json.dumps(value))
        with self.transaction() as t, self.assertRaisesRegex(ValueError, "manifest"):
            t.install()
        self.assert_originals()

    def test_active_transaction_blocks_another_and_exclusive_rename_preserves_destination(self):
        self.prepare()
        with self.transaction() as t:
            t.install()
        with self.transaction(self.directory.parent / "run2") as t, self.assertRaisesRegex(ValueError, "existing transaction"):
            t.prepare(self.stage, "test.1")
        a, b = self.base / "source", self.base / "destination"
        a.mkdir(); b.mkdir()
        with self.assertRaises(OSError):
            tx.rename_exclusive(a, b)
        self.assertTrue(a.exists() and b.exists())

    def test_host_guard_detects_hosting_service_and_retains_executable_only(self):
        rows = "123 /Applications/Logic Pro Creator Studio.app/Contents/MacOS/Logic Pro\n456 /System/Library/Frameworks/AudioToolbox.framework/AUHostingServiceXPC_arrow\n"
        with patch.object(tx.subprocess, "check_output", return_value=rows), self.assertRaisesRegex(ValueError, "Close audio hosts"):
            tx.hosts_closed()
        with patch.object(tx.subprocess, "check_output", return_value="9 /usr/bin/python3\n"):
            tx.hosts_closed()

    def test_host_guard_detects_installed_fl_studio_executable(self):
        rows = "123 /Applications/FL Studio 2026.app/Contents/MacOS/OsxFL\n"
        with patch.object(tx.subprocess, "check_output", return_value=rows), self.assertRaisesRegex(ValueError, "OsxFL"):
            tx.hosts_closed()
        with patch.object(tx.subprocess, "check_output", return_value="9 /usr/bin/python3\n"):
            tx.hosts_closed()


if __name__ == "__main__":
    unittest.main()
