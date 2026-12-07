import hashlib
import importlib.util
import json
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile
import unittest
import zipfile

spec = importlib.util.spec_from_file_location(
    "build_installers", Path(__file__).resolve().parents[1] / "build_installers.py")
installers = importlib.util.module_from_spec(spec)
spec.loader.exec_module(installers)

PRODUCTS = [
    {"id": "tuner", "name": "Sattari Tuner", "formats": ["AU", "VST3", "Standalone"], "standalone": True},
    {"id": "sattari-arp", "name": "Sattari Arp", "formats": ["AU", "VST3"], "standalone": False},
]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write_common(stage, platform_name, status="internal-candidate-not-public-release"):
    (stage / "LICENSE").write_text("GPLv3\n")
    (stage / "LICENSING.md").write_text("licensing\n")
    (stage / "Notices").mkdir()
    (stage / "Notices/JUCE-LICENSE.md").write_text("juce\n")
    files = {p.relative_to(stage).as_posix(): digest(p) for p in sorted(stage.rglob("*")) if p.is_file()}
    manifest = {"schemaVersion": 1, "candidate": "rc-test", "platform": platform_name, "status": status,
                "products": PRODUCTS, "signature": "ad-hoc", "sourceRevision": "abc123", "files": files}
    (stage / "manifest.json").write_text(json.dumps(manifest))


def windows_candidate(directory, tamper=False, status="internal-candidate-not-public-release"):
    stage = directory / "Sattari-Suite-windows-x64-rc-test"
    for product in PRODUCTS:
        binary = stage / "VST3" / (product["name"] + ".vst3") / "Contents/x86_64-win" / (product["name"] + ".vst3")
        binary.parent.mkdir(parents=True)
        binary.write_bytes(b"MZ plugin")
        if product["standalone"]:
            (stage / "Standalone").mkdir(exist_ok=True)
            (stage / "Standalone" / (product["name"] + ".exe")).write_bytes(b"MZ app")
    write_common(stage, "windows-x64", status)
    if tamper:
        (stage / "Standalone/Sattari Tuner.exe").write_bytes(b"MZ changed")
    archive = directory / "candidate.zip"
    with zipfile.ZipFile(archive, "w") as package:
        for path in sorted(stage.rglob("*")):
            if path.is_file():
                package.write(path, path.relative_to(directory))
    return archive


class VersionTests(unittest.TestCase):
    def test_versions(self):
        self.assertEqual(installers.check_version("0.1.0"), "0.1.0.0")
        self.assertEqual(installers.check_version("1.2.3-beta.1"), "1.2.3.0")
        for bad in ("1.2", "v1.2.3", "1.2.3 beta", '1.2.3"'):
            with self.assertRaises(ValueError):
                installers.check_version(bad)


class WindowsStageTests(unittest.TestCase):
    def test_stage_writes_inno_inputs(self):
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            archive = windows_candidate(temp)
            self.assertEqual(installers.main(["stage-windows", "--archive", str(archive),
                                              "--out", str(temp / "stage"), "--version", "0.1.0-beta.1"]), 0)
            stage = Path(json.loads((temp / "stage/stage.json").read_text())["stage"])
            defines = (stage / "products.iss").read_text()
            self.assertIn('#define SuiteVersion "0.1.0-beta.1"', defines)
            self.assertIn('#define SuiteNumericVersion "0.1.0.0"', defines)
            icons = (stage / "icons.iss").read_text()
            self.assertIn('Filename: "{app}\\Sattari Tuner.exe"', icons)
            self.assertNotIn("Arp", icons)
            self.assertIn("/tree/abc123", (stage / "SOURCE.txt").read_text())

    def test_rejects_changed_payload(self):
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            archive = windows_candidate(temp, tamper=True)
            self.assertEqual(installers.main(["stage-windows", "--archive", str(archive),
                                              "--out", str(temp / "stage"), "--version", "0.1.0"]), 1)

    def test_rejects_prepared_only_candidate(self):
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            archive = windows_candidate(temp, status="prepared-not-fully-qualified")
            self.assertEqual(installers.main(["stage-windows", "--archive", str(archive),
                                              "--out", str(temp / "stage"), "--version", "0.1.0"]), 1)

    def test_iss_references_generated_includes(self):
        script = (installers.ROOT / "packaging/installers/windows/SattariSuite.iss").read_text()
        for needle in ('"products.iss"', '"icons.iss"', "{#SuiteVersion}", "{commoncf64}\\VST3",
                       "B2525322-7F5F-4172-A2DB-8747F814EAA2"):
            self.assertIn(needle, script)


@unittest.skipUnless(sys.platform == "darwin", "pkgbuild/productbuild are macOS tools")
class MacPackageTests(unittest.TestCase):
    def make_bundle(self, path, identifier):
        executable = path / "Contents/MacOS/main"
        executable.parent.mkdir(parents=True)
        executable.write_text("#!/bin/sh\nexit 0\n")
        executable.chmod(0o755)
        with (path / "Contents/Info.plist").open("wb") as stream:
            plistlib.dump({"CFBundleIdentifier": identifier, "CFBundleExecutable": "main",
                           "CFBundleShortVersionString": "0.1.0", "CFBundlePackageType": "BNDL"}, stream)
        subprocess.run(["codesign", "--force", "--sign", "-", str(path)], check=True, capture_output=True)

    def test_unsigned_pkg_contains_each_format(self):
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            stage = temp / "Sattari-Suite-macos-universal-rc-test"
            payload = stage / "Sattari Hub.app/Contents/Resources/Payload/build/all/plugins"
            for product in PRODUCTS:
                for kind in product["formats"]:
                    bundle = payload / product["id"] / "Release" / kind / (product["name"] + installers.MAC_EXTENSIONS[kind])
                    self.make_bundle(bundle, f"com.test.{product['id']}.{kind.lower()}")
            write_common(stage, "macos-universal")
            archive = temp / "candidate.zip"
            subprocess.run(["ditto", "-c", "-k", "--keepParent", str(stage), str(archive)], check=True)
            self.assertEqual(installers.main(["macos", "--archive", str(archive), "--output", str(temp / "out"),
                                              "--version", "0.1.0"]), 0)
            package = temp / "out/Sattari-Audio-0.1.0-macos-unsigned.pkg"
            expanded = temp / "expanded"
            subprocess.run(["pkgutil", "--expand-full", str(package), str(expanded)], check=True)
            distribution = (expanded / "Distribution").read_text()
            for kind in ("au", "vst3", "standalone", "legal"):
                self.assertIn(f"com.sattari.installer.{kind}", distribution)
            self.assertTrue((expanded / "sattari-vst3.pkg/Payload/Sattari Arp.vst3").is_dir())
            self.assertTrue((expanded / "sattari-standalone.pkg/Payload/Sattari Tuner.app").is_dir())
            self.assertFalse((expanded / "sattari-standalone.pkg/Payload/Sattari Arp.app").exists())
            self.assertTrue((expanded / "sattari-au.pkg/Scripts/postinstall").is_file())
            self.assertIn("/tree/abc123", (expanded / "sattari-legal.pkg/Payload/SOURCE.txt").read_text())

    def test_signed_installer_requires_developer_id_candidate(self):
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            stage = temp / "Sattari-Suite-macos-universal-rc-test"
            stage.mkdir()
            write_common(stage, "macos-universal")
            archive = temp / "candidate.zip"
            subprocess.run(["ditto", "-c", "-k", "--keepParent", str(stage), str(archive)], check=True)
            self.assertEqual(installers.main(["macos", "--archive", str(archive), "--output", str(temp / "out"),
                                              "--version", "0.1.0", "--installer-identity", "Developer ID Installer: X"]), 1)


if __name__ == "__main__":
    unittest.main()
