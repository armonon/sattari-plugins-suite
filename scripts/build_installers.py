#!/usr/bin/env python3
"""Turn a qualified suite candidate archive into end-user installers.

Input is always the exact archive written by ``scripts/qualify_suite.py``; nothing
is rebuilt. Every payload file is checked against that archive's manifest before
packaging, so the installer carries the binaries that passed qualification.

  Windows (on Windows, Inno Setup 6):
    build_installers.py stage-windows   --archive Sattari-Suite-windows-x64-X.zip --out build/win-stage --version 0.1.0
    (optional: Authenticode-sign the staged .exe/.dll/.vst3 files here)
    build_installers.py compile-windows --stage build/win-stage --output build/installers [--vc-redist vc_redist.x64.exe]
    (optional: Authenticode-sign the resulting setup .exe)

  macOS (productbuild; signing and notarization optional):
    build_installers.py macos --archive Sattari-Suite-macos-universal-X.zip --output build/installers --version 0.1.0 \
        [--installer-identity "Developer ID Installer: ..."] \
        [--notary-profile NAME | --notary-key AuthKey.p8 --notary-key-id ID --notary-issuer UUID]

An installer is not a release approval: see docs/launch-readiness.md.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SOURCE_URL = "https://github.com/armonon/sattari-plugins-suite"
VERSION = re.compile(r"^(\d+)\.(\d+)\.(\d+)(?:-[0-9A-Za-z.]+)?$")
MAC_LOCATIONS = {
    "AU": "/Library/Audio/Plug-Ins/Components",
    "VST3": "/Library/Audio/Plug-Ins/VST3",
    "Standalone": "/Applications/Sattari Audio",
}
MAC_EXTENSIONS = {"AU": ".component", "VST3": ".vst3", "Standalone": ".app"}
MAC_CHOICES = {
    "AU": ("Audio Unit plug-ins", "For Logic Pro, GarageBand and other AU hosts."),
    "VST3": ("VST3 plug-ins", "For Ableton Live, FL Studio, Cubase, Reaper, Bitwig and other VST3 hosts."),
    "Standalone": ("Standalone apps", "Run the plug-ins without a DAW. Installed in /Applications/Sattari Audio."),
}
BUNDLE_PREFIX = "com.sattari.installer"


def sha256(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def check_version(version):
    match = VERSION.match(version)
    if not match:
        raise ValueError(f"Version must look like 1.2.3 or 1.2.3-beta.1, got {version!r}")
    return ".".join(match.groups()) + ".0"


def run(command, **kwargs):
    print("+ " + " ".join(str(part) for part in command), flush=True)
    return subprocess.run([str(part) for part in command], check=True, **kwargs)


def extract(archive, destination, mac):
    """Extract a qualified archive and return its single top-level candidate folder."""
    destination.mkdir(parents=True, exist_ok=False)
    if mac:
        # ditto restores the symlinks and extended attributes signed bundles rely on.
        run(["ditto", "-x", "-k", archive, destination])
    else:
        with zipfile.ZipFile(archive) as package:
            for member in package.namelist():
                target = (destination / member).resolve()
                if destination.resolve() not in target.parents and target != destination.resolve():
                    raise ValueError(f"Unsafe path in archive: {member}")
            package.extractall(destination)
    folders = [p for p in destination.iterdir() if p.is_dir() and p.name != "__MACOSX"]
    if len(folders) != 1:
        raise ValueError(f"Expected one candidate folder in {archive}, found {len(folders)}")
    return folders[0]


def verify_candidate(stage, platform_name):
    """Check the extracted payload byte-for-byte against the qualifier's manifest."""
    manifest = json.loads((stage / "manifest.json").read_text())
    if manifest.get("schemaVersion") != 1 or manifest.get("platform") != platform_name:
        raise ValueError(f"Not a {platform_name} suite candidate: {stage}")
    if manifest.get("status") != "internal-candidate-not-public-release":
        raise ValueError(f"Candidate was not fully qualified (status {manifest.get('status')!r})")
    files = manifest.get("files")
    if not isinstance(files, dict) or not files:
        raise ValueError("Candidate manifest lists no files")
    for relative, expected in files.items():
        path = stage / relative
        if not path.is_file():
            raise ValueError(f"Missing qualified file: {relative}")
        if sha256(path) != expected:
            raise ValueError(f"Qualified file changed: {relative}")
    return manifest


def source_text(manifest, version, source_url):
    revision = manifest.get("sourceRevision", "unknown")
    return (
        f"Sattari Audio Suite {version}\n"
        f"Candidate: {manifest.get('candidate')}  Platform: {manifest.get('platform')}\n\n"
        "This software is free and open source. See LICENSE.txt and LICENSING.md.\n"
        "Third-party license notices are in the Notices folder.\n\n"
        "Complete corresponding source for these exact binaries:\n"
        f"  {source_url}/tree/{revision}\n"
        f"  git clone {source_url}.git && git checkout {revision}\n\n"
        "The qualified candidate archive for this build also contains\n"
        "source-snapshot.tar.gz with every build input and pinned SDK, and\n"
        "Validation/source-inputs.json with per-file hashes.\n"
    )


def inno_string(value):
    if any(ch in value for ch in '"\r\n'):
        raise ValueError(f"Unsupported character in installer text: {value!r}")
    return value


# ---------------------------------------------------------------------------
# Windows
# ---------------------------------------------------------------------------
def stage_windows(args):
    numeric = check_version(args.version)
    out = args.out.resolve()
    if out.exists():
        raise ValueError(f"Refusing to reuse stage directory {out}")
    stage = extract(args.archive.resolve(), out, mac=False)
    manifest = verify_candidate(stage, "windows-x64")
    icons = []
    for product in manifest["products"]:
        name = inno_string(product["name"])
        bundle = stage / "VST3" / (name + ".vst3")
        if not bundle.is_dir():
            raise ValueError(f"Missing VST3 bundle for {name}")
        if product.get("standalone"):
            if not (stage / "Standalone" / (name + ".exe")).is_file():
                raise ValueError(f"Missing standalone app for {name}")
            icons.append(f'Name: "{{group}}\\{name}"; Filename: "{{app}}\\{name}.exe"; Components: standalone')
    (stage / "SOURCE.txt").write_text(source_text(manifest, args.version, args.source_url))
    (stage / "products.iss").write_text(
        "; Generated by scripts/build_installers.py - do not edit.\n"
        f'#define SuiteVersion "{inno_string(args.version)}"\n'
        f'#define SuiteNumericVersion "{numeric}"\n'
        f'#define SourceUrl "{inno_string(args.source_url)}"\n')
    (stage / "icons.iss").write_text("\n".join(icons) + "\n")
    (out / "stage.json").write_text(json.dumps(
        {"stage": str(stage), "version": args.version, "candidate": manifest["candidate"],
         "sourceRevision": manifest.get("sourceRevision")}, indent=2) + "\n")
    print(stage, flush=True)
    return stage


def find_iscc(explicit):
    candidates = [explicit] if explicit else []
    candidates.append(shutil.which("iscc"))
    for base in (os.environ.get("ProgramFiles(x86)"), os.environ.get("ProgramFiles")):
        if base:
            candidates.append(str(Path(base) / "Inno Setup 6" / "ISCC.exe"))
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return candidate
    raise ValueError("Inno Setup 6 compiler (ISCC.exe) not found; install it or pass --iscc")


def compile_windows(args):
    record = json.loads((args.stage.resolve() / "stage.json").read_text())
    stage = Path(record["stage"])
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    command = [find_iscc(args.iscc), f"/DStageDir={stage}", f"/DOutputDir={output}"]
    if args.vc_redist:
        command.append(f"/DVcRedist={args.vc_redist.resolve()}")
    command.append(ROOT / "packaging/installers/windows/SattariSuite.iss")
    run(command)
    installer = output / f"Sattari-Audio-{record['version']}-windows-x64-setup.exe"
    if not installer.is_file():
        raise ValueError(f"Inno Setup did not produce {installer}")
    print(installer, flush=True)
    return installer


# ---------------------------------------------------------------------------
# macOS
# ---------------------------------------------------------------------------
def locate_mac_bundles(stage, products):
    """The qualifier moves bundles into the Hub payload; find each one by name."""
    found = {}
    for product in products:
        for kind in product["formats"]:
            filename = product["name"] + MAC_EXTENSIONS[kind]
            matches = [p for p in stage.rglob(filename) if p.is_dir() and p.parent.name == kind]
            if len(matches) != 1:
                raise ValueError(f"Expected exactly one {filename} in the candidate, found {len(matches)}")
            found.setdefault(kind, []).append(matches[0])
    return found


def require_signature(bundle, developer_id):
    run(["codesign", "--verify", "--deep", "--strict", bundle], stdout=subprocess.DEVNULL)
    if developer_id:
        details = subprocess.run(["codesign", "-dvv", str(bundle)], capture_output=True, text=True, check=True).stderr
        if "Authority=Developer ID Application:" not in details or "Timestamp=" not in details:
            raise ValueError(f"Not Developer ID signed with a secure timestamp: {bundle}")


def component_plist(root, destination):
    """Analyze a payload and mark every bundle non-relocatable.

    Without this, Installer may "upgrade" a same-identifier bundle it finds
    elsewhere on disk (e.g. a dev build) instead of installing to the stated folder.
    """
    run(["pkgbuild", "--analyze", "--root", root, destination])
    with destination.open("rb") as stream:
        entries = plistlib.load(stream)
    for entry in entries:
        entry["BundleIsRelocatable"] = False
        entry["BundleOverwriteAction"] = "upgrade"
    with destination.open("wb") as stream:
        plistlib.dump(entries, stream)


def distribution_xml(version, kinds, packages):
    choices = []
    outline = []
    for kind in kinds:
        identifier = f"{BUNDLE_PREFIX}.{kind.lower()}"
        title, description = MAC_CHOICES[kind]
        outline.append(f'        <line choice="{identifier}"/>')
        choices.append(
            f'    <choice id="{identifier}" title="{title}" description="{description}">\n'
            f'        <pkg-ref id="{identifier}"/>\n'
            '    </choice>\n'
            f'    <pkg-ref id="{identifier}" version="{version}" onConclusion="none">{packages[kind]}</pkg-ref>')
    legal = f"{BUNDLE_PREFIX}.legal"
    return (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<installer-gui-script minSpecVersion="2">\n'
        f'    <title>Sattari Audio Suite {version}</title>\n'
        '    <welcome file="welcome.txt"/>\n'
        '    <options customize="allow" require-scripts="false" hostArchitectures="arm64,x86_64"/>\n'
        '    <domains enable_anywhere="false" enable_currentUserHome="false" enable_localSystem="true"/>\n'
        '    <os-version min="13.3"/>\n'
        '    <choices-outline>\n' + "\n".join(outline) + "\n"
        f'        <line choice="{legal}"/>\n'
        '    </choices-outline>\n' + "\n".join(choices) + "\n"
        f'    <choice id="{legal}" visible="false"><pkg-ref id="{legal}"/></choice>\n'
        f'    <pkg-ref id="{legal}" version="{version}" onConclusion="none">{packages["Legal"]}</pkg-ref>\n'
        '</installer-gui-script>\n')


def build_macos(args):
    check_version(args.version)
    if sys.platform != "darwin":
        raise ValueError("The macOS installer must be built on macOS")
    notarize = bool(args.notary_profile or args.notary_key)
    if notarize and not args.installer_identity:
        raise ValueError("Notarization requires --installer-identity (a signed package)")
    if args.notary_key and not (args.notary_key_id and args.notary_issuer):
        raise ValueError("--notary-key needs --notary-key-id and --notary-issuer")
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    suffix = "" if args.installer_identity else "-unsigned"
    final = output / f"Sattari-Audio-{args.version}-macos{suffix}.pkg"
    if final.exists():
        raise ValueError(f"Refusing to overwrite {final}")
    with tempfile.TemporaryDirectory(prefix="sattari-pkg-") as temp:
        work = Path(temp)
        stage = extract(args.archive.resolve(), work / "candidate", mac=True)
        manifest = verify_candidate(stage, "macos-universal")
        developer_id = manifest.get("signature") == "Developer ID"
        if args.installer_identity and not developer_id:
            raise ValueError("A signed installer needs a candidate qualified with --sign-identity (Developer ID)")
        bundles = locate_mac_bundles(stage, manifest["products"])
        kinds = [kind for kind in ("AU", "VST3", "Standalone") if kind in bundles]
        packages = {}
        components = work / "components"
        components.mkdir()
        for kind in kinds:
            root = work / "roots" / kind
            root.mkdir(parents=True)
            for bundle in bundles[kind]:
                require_signature(bundle, developer_id)
                run(["ditto", bundle, root / bundle.name])
            plist = work / f"{kind}.plist"
            component_plist(root, plist)
            name = f"sattari-{kind.lower()}.pkg"
            command = ["pkgbuild", "--root", root, "--component-plist", plist,
                       "--identifier", f"{BUNDLE_PREFIX}.{kind.lower()}", "--version", args.version,
                       "--install-location", MAC_LOCATIONS[kind]]
            if kind == "AU":
                command += ["--scripts", ROOT / "packaging/installers/macos/au-scripts"]
            run([*command, components / name])
            packages[kind] = name
        legal = work / "roots" / "Legal"
        legal.mkdir(parents=True)
        shutil.copy2(stage / "LICENSE", legal / "LICENSE.txt")
        shutil.copy2(stage / "LICENSING.md", legal / "LICENSING.md")
        shutil.copy2(stage / "manifest.json", legal / "manifest.json")
        shutil.copytree(stage / "Notices", legal / "Notices")
        (legal / "SOURCE.txt").write_text(source_text(manifest, args.version, args.source_url))
        run(["pkgbuild", "--root", legal, "--identifier", f"{BUNDLE_PREFIX}.legal", "--version", args.version,
             "--install-location", "/Library/Application Support/Sattari Audio/Legal", components / "sattari-legal.pkg"])
        packages["Legal"] = "sattari-legal.pkg"
        resources = work / "resources"
        resources.mkdir()
        (resources / "welcome.txt").write_text(
            f"Sattari Audio Suite {args.version}\n\n"
            "This installs the Sattari plug-ins for all users:\n"
            "  - Audio Units in /Library/Audio/Plug-Ins/Components\n"
            "  - VST3 in /Library/Audio/Plug-Ins/VST3\n"
            "  - Standalone apps in /Applications/Sattari Audio\n\n"
            "Click Customize to choose formats. Quit your DAW before installing,\n"
            "then rescan plug-ins.\n\n"
            "Sattari Audio is free and open source software. Licenses and the link to\n"
            "the exact source code are installed in\n"
            "/Library/Application Support/Sattari Audio/Legal.\n")
        distribution = work / "distribution.xml"
        distribution.write_text(distribution_xml(args.version, kinds, packages))
        unsigned = work / "unsigned.pkg"
        run(["productbuild", "--distribution", distribution, "--package-path", components,
             "--resources", resources, unsigned])
        if args.installer_identity:
            signed = work / "signed.pkg"
            run(["productsign", "--timestamp", "--sign", args.installer_identity, unsigned, signed])
            run(["pkgutil", "--check-signature", signed])
            unsigned = signed
        if notarize:
            auth = (["--keychain-profile", args.notary_profile] if args.notary_profile else
                    ["--key", args.notary_key, "--key-id", args.notary_key_id, "--issuer", args.notary_issuer])
            result = subprocess.run(["xcrun", "notarytool", "submit", str(unsigned), *map(str, auth),
                                     "--wait", "--output-format", "json"], capture_output=True, text=True)
            print(result.stdout, result.stderr, flush=True)
            status = json.loads(result.stdout or "{}").get("status") if result.stdout.strip().startswith("{") else None
            if result.returncode != 0 or status != "Accepted":
                raise ValueError(f"Notarization was not accepted (status {status!r})")
            run(["xcrun", "stapler", "staple", unsigned])
            run(["xcrun", "stapler", "validate", unsigned])
            run(["spctl", "--assess", "--type", "install", "--verbose=2", unsigned])
        shutil.copy2(unsigned, final)
    print(final, flush=True)
    return final


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    stage = commands.add_parser("stage-windows", help="Extract and verify a Windows candidate for Inno Setup")
    stage.add_argument("--archive", type=Path, required=True)
    stage.add_argument("--out", type=Path, required=True)
    stage.add_argument("--version", required=True)
    stage.add_argument("--source-url", default=DEFAULT_SOURCE_URL)
    stage.set_defaults(handler=stage_windows)

    compile_ = commands.add_parser("compile-windows", help="Compile the staged Windows installer")
    compile_.add_argument("--stage", type=Path, required=True)
    compile_.add_argument("--output", type=Path, required=True)
    compile_.add_argument("--iscc")
    compile_.add_argument("--vc-redist", type=Path)
    compile_.set_defaults(handler=compile_windows)

    mac = commands.add_parser("macos", help="Build the macOS .pkg installer")
    mac.add_argument("--archive", type=Path, required=True)
    mac.add_argument("--output", type=Path, required=True)
    mac.add_argument("--version", required=True)
    mac.add_argument("--source-url", default=DEFAULT_SOURCE_URL)
    mac.add_argument("--installer-identity")
    mac.add_argument("--notary-profile")
    mac.add_argument("--notary-key")
    mac.add_argument("--notary-key-id")
    mac.add_argument("--notary-issuer")
    mac.set_defaults(handler=build_macos)

    args = parser.parse_args(argv)
    try:
        args.handler(args)
    except (ValueError, subprocess.CalledProcessError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
