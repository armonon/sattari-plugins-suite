#!/usr/bin/env python3
"""Turn a frozen tuning candidate into one Mac download for alpha testers.

    python3 scripts/package_tuning_alpha.py --candidate DIR --version 0.1.0-alpha.1 --output DIR
        [--format dmg|pkg] [--app-identity ID] [--notary-profile NAME]
        [--installer-identity "Developer ID Installer: ..."]

dmg (default): disk image with an "Install Auto Pitch + POLY" app. Only needs the Developer ID
Application identity, so it can be notarized without an Installer certificate.
pkg: one-click installer; needs an Installer certificate to be notarized.

Input is the folder written by freeze_tuning_candidate.py. Every file is checked
against its manifest, and the four bundles are copied, never rebuilt or re-signed.
Nothing is installed or published here. With --notary-profile the finished file
is sent to Apple, and only a file that Apple accepted is written to --output.
"""
import argparse
import json
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

import build_installers as installers

ROOT = installers.ROOT
PREFIX = "com.sattari.tuning-alpha"
SUPPORT = "/Library/Application Support/Sattari Audio/Tuning Alpha"
INSTALLER = "Install Sattari Tuning Alpha.pkg"
GUIDE = "Start Here.html"
PACKAGING = ROOT / "packaging/tuning-alpha"


def verify(candidate):
    manifest = json.loads((candidate / "manifest.json").read_text())
    if manifest.get("publicReleaseApproved") is not False or not manifest.get("checks"):
        raise ValueError("Not a frozen tuning candidate with recorded checks")
    for relative, expected in manifest["files"].items():
        path = candidate / relative
        if "sha256" in expected and (path.is_symlink() or not path.is_file()
                                     or installers.sha256(path) != expected["sha256"]):
            raise ValueError(f"Frozen file changed: {relative}")
    return manifest


def distribution(version):
    choices = (("au", "Audio Units", "For Logic Pro and GarageBand."),
               ("vst3", "VST3", "For Ableton Live, FL Studio, Bitwig, Cubase, Reaper and others."))
    lines = ['<?xml version="1.0" encoding="utf-8"?>', '<installer-gui-script minSpecVersion="2">',
             f"<title>Sattari Tuning Alpha {version}</title>", '<welcome file="welcome.txt"/>',
             '<license file="LICENSE.txt"/>',
             '<options customize="allow" require-scripts="false" hostArchitectures="arm64,x86_64"/>',
             '<domains enable_anywhere="false" enable_currentUserHome="false" enable_localSystem="true"/>',
             '<allowed-os-versions><os-version min="13.3"/></allowed-os-versions>', "<choices-outline>"]
    lines += [f'<line choice="{PREFIX}.{kind}"/>' for kind in ("au", "vst3", "support")]
    lines.append("</choices-outline>")
    for kind, title, description in choices:
        lines.append(f'<choice id="{PREFIX}.{kind}" title="{title}" description="{description}">'
                     f'<pkg-ref id="{PREFIX}.{kind}"/></choice>')
    lines.append(f'<choice id="{PREFIX}.support" visible="false"><pkg-ref id="{PREFIX}.support"/></choice>')
    lines += [f'<pkg-ref id="{PREFIX}.{kind}" version="{version}">{kind}.pkg</pkg-ref>'
              for kind in ("au", "vst3", "support")]
    return "\n".join(lines + ["</installer-gui-script>\n"])


def notarize(path, profile, staple=True):
    result = subprocess.run(["xcrun", "notarytool", "submit", str(path), "--keychain-profile", profile,
                             "--wait", "--output-format", "json"], capture_output=True, text=True)
    status = json.loads(result.stdout).get("status") if result.stdout.strip().startswith("{") else None
    if result.returncode or status != "Accepted":
        raise ValueError(f"Apple did not accept the file ({status}): {result.stdout}{result.stderr}")
    if staple:
        installers.run(["xcrun", "stapler", "staple", path])
        installers.run(["xcrun", "stapler", "validate", path])


def build_dmg(candidate, manifest, support, work, output, args):
    """A disk image with an "Install" app that copies the exact tested plugins
    into the user's plug-in folders, plus the guide, licences and notices."""
    if args.notary_profile and not args.app_identity:
        raise ValueError("--notary-profile needs --app-identity for a disk image")
    plugins = work / "plugins"
    plugins.mkdir()
    for kind, extension in (("AU", ".component"), ("VST3", ".vst3")):
        for product in manifest["products"]:
            bundle = candidate / kind / (product["name"] + extension)
            installers.require_signature(bundle, manifest["signature"] == "Developer ID")
            installers.run(["ditto", bundle, plugins / bundle.name])
    if args.notary_profile:
        # Ticket each plugin itself too, so it opens offline once copied out.
        installers.run(["ditto", "-c", "-k", plugins, work / "plugins.zip"])
        notarize(work / "plugins.zip", args.notary_profile, staple=False)
        for bundle in sorted(plugins.iterdir()):
            installers.run(["xcrun", "stapler", "staple", bundle])
            installers.run(["xcrun", "stapler", "validate", bundle])

    image = work / "image"
    image.mkdir()
    app = image / "Install Auto Pitch + POLY.app"
    script = work / "installer.applescript"
    script.write_text((PACKAGING / "installer.applescript").read_text().replace("@VERSION@", args.version))
    installers.run(["osacompile", "-o", app, script])
    plist = app / "Contents/Info.plist"
    for key, value in (("CFBundleIdentifier", "com.Sattari.TuningAlphaInstaller"), ("CFBundleShortVersionString", args.version),
                       ("CFBundleVersion", args.version), ("LSMinimumSystemVersion", "13.3")):
        installers.run(["plutil", "-replace", key, "-string", value, plist])
    for key in re.findall(r'"((?:NS[A-Za-z]+UsageDescription)|LSMinimumSystemVersionByArchitecture)"',
                          subprocess.run(["plutil", "-convert", "json", "-o", "-", plist], capture_output=True, text=True, check=True).stdout):
        installers.run(["plutil", "-remove", key, plist])
    resources = app / "Contents/Resources"
    shutil.copy2(PACKAGING / "install_payload.sh", resources / "install_payload.sh")
    (resources / "install_payload.sh").chmod(0o755)
    for bundle in sorted(plugins.iterdir()):
        installers.run(["ditto", bundle, resources / bundle.name])
    if args.app_identity:
        installers.run(["codesign", "--force", "--options", "runtime", "--timestamp", "--sign", args.app_identity, app])
        installers.run(["codesign", "--verify", "--deep", "--strict", app])

    shutil.copytree(support, image / "Licences and source", ignore=shutil.ignore_patterns(GUIDE, "*.command"))
    shutil.copy2(support / GUIDE, image / GUIDE)
    draft = work / "draft.dmg"
    installers.run(["hdiutil", "create", "-quiet", "-volname", "Auto Pitch + POLY " + args.version, "-srcfolder", image,
                    "-fs", "HFS+", "-format", "UDZO", draft])
    if args.app_identity:
        installers.run(["codesign", "--force", "--timestamp", "--sign", args.app_identity, draft])
    if args.notary_profile:
        notarize(draft, args.notary_profile)
    shutil.copy2(draft, output)


def build_pkg(candidate, manifest, support, work, download, args, name, versions):
    developer_id = manifest["signature"] == "Developer ID"
    parts, folder = work / "parts", work / name
    parts.mkdir(), folder.mkdir()
    for kind, extension, location in (("AU", ".component", installers.MAC_LOCATIONS["AU"]),
                                      ("VST3", ".vst3", installers.MAC_LOCATIONS["VST3"])):
        root = work / "root" / kind
        root.mkdir(parents=True)
        for product in manifest["products"]:
            bundle = candidate / kind / (product["name"] + extension)
            installers.require_signature(bundle, developer_id)
            installers.run(["ditto", bundle, root / bundle.name])
        plist = work / f"{kind}.plist"
        installers.component_plist(root, plist)
        command = ["pkgbuild", "--root", root, "--component-plist", plist, "--identifier",
                   f"{PREFIX}.{kind.lower()}", "--version", args.version, "--install-location", location]
        if kind == "AU":
            command += ["--scripts", ROOT / "packaging/installers/macos/au-scripts"]
        installers.run([*command, parts / f"{kind.lower()}.pkg"])
    installers.run(["pkgbuild", "--root", support, "--identifier", f"{PREFIX}.support", "--version",
                    args.version, "--install-location", SUPPORT, parts / "support.pkg"])
    resources = work / "resources"
    resources.mkdir()
    shutil.copy2(candidate / "LICENSE", resources / "LICENSE.txt")
    (resources / "welcome.txt").write_text(
        f"Sattari Tuning Alpha {args.version}\n\n{versions} (experimental)\n\n"
        "This is an early test build. Work on copies of your projects.\n"
        "Quit your DAW before you continue.\n\n"
        f"To remove it later, open {SUPPORT}\nand double-click Uninstall.command.\n")
    (work / "distribution.xml").write_text(distribution(args.version))
    package = folder / INSTALLER
    unsigned = work / "unsigned.pkg"
    installers.run(["productbuild", "--distribution", work / "distribution.xml", "--package-path", parts,
                    "--resources", resources, unsigned])
    if args.installer_identity:
        installers.run(["productsign", "--timestamp", "--sign", args.installer_identity, unsigned, package])
    else:
        shutil.copy2(unsigned, package)
    shutil.copy2(ROOT / "docs/alpha/TESTER-GUIDE.html", folder / GUIDE)
    installers.run(["ditto", "-c", "-k", "--norsrc", "--keepParent", folder, download])


def build(args):
    installers.check_version(args.version)
    candidate = args.candidate.resolve()
    manifest = verify(candidate)
    developer_id = manifest["signature"] == "Developer ID"
    if args.installer_identity and not developer_id:
        raise ValueError("A signed installer needs Developer ID signed plugins")
    name = f"Sattari-Tuning-Alpha-{args.version}-mac"
    dmg = args.format == "dmg"
    download = args.output / f"{name}.{'dmg' if dmg else 'zip'}"
    source = args.output / f"{name}-source.tar.gz"
    if download.exists() or source.exists():
        raise ValueError(f"Refusing to overwrite {name}; use a new version")
    args.output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="sattari-alpha-") as temporary:
        work = Path(temporary)
        support = work / "root/support"
        support.mkdir(parents=True)
        shutil.copy2(candidate / "LICENSE", support / "LICENSE.txt")
        shutil.copy2(candidate / "LICENSING.md", support)
        shutil.copytree(candidate / "Notices", support / "Notices")
        shutil.copy2(ROOT / "docs/alpha/TESTER-GUIDE.html", support / GUIDE)
        shutil.copy2(ROOT / "packaging/tuning-alpha/Uninstall.command", support)
        versions = "\n".join(f"{p['name']} {p['version']}" for p in manifest["products"])
        source_digest = installers.sha256(candidate / "source-snapshot.tar.gz")
        (support / "SOURCE.txt").write_text(
            f"Sattari Tuning Alpha {args.version}\n{versions}\nBuild: {manifest['candidate']}\n\n"
            f"The complete source for these exact plugins is {source.name},\n"
            f"offered beside this download.\nSHA-256: {source_digest}\n")
        if dmg:
            build_dmg(candidate, manifest, support, work, download, args)
        else:
            build_pkg(candidate, manifest, support, work, download, args, name, versions)
        shutil.copy2(candidate / "source-snapshot.tar.gz", source)
    sums = args.output / f"{name}-SHA256.txt"
    sums.write_text("".join(f"{installers.sha256(p)}  {p.name}\n" for p in (download, source)))
    print(json.dumps({"download": str(download), "source": str(source), "checksums": str(sums),
                      "plugins": manifest["signature"], "downloadSigned": bool(args.app_identity if dmg else args.installer_identity),
                      "notarized": bool(dmg and args.notary_profile)}, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--format", choices=("dmg", "pkg"), default="dmg")
    parser.add_argument("--app-identity", help="Developer ID Application identity, for the disk image")
    parser.add_argument("--notary-profile", help="notarytool keychain profile, for the disk image")
    parser.add_argument("--installer-identity")
    try:
        build(parser.parse_args())
    except (ValueError, OSError, KeyError, subprocess.CalledProcessError) as error:
        print(str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
