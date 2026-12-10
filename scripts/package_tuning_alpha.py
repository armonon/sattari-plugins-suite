#!/usr/bin/env python3
"""Turn a frozen tuning candidate into one Mac download for alpha testers.

    python3 scripts/package_tuning_alpha.py --candidate DIR --version 0.1.0-alpha.1 --output DIR
        [--installer-identity "Developer ID Installer: ..."]

Input is the folder written by freeze_tuning_candidate.py. Every file is checked
against its manifest, and the four bundles are copied, never rebuilt or re-signed.
Nothing is installed, uploaded or notarized here.
"""
import argparse
import json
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


def build(args):
    installers.check_version(args.version)
    candidate = args.candidate.resolve()
    manifest = verify(candidate)
    developer_id = manifest["signature"] == "Developer ID"
    if args.installer_identity and not developer_id:
        raise ValueError("A signed installer needs Developer ID signed plugins")
    name = f"Sattari-Tuning-Alpha-{args.version}-mac"
    download, source = args.output / f"{name}.zip", args.output / f"{name}-source.tar.gz"
    if download.exists() or source.exists():
        raise ValueError(f"Refusing to overwrite {name}; use a new version")
    args.output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="sattari-alpha-") as temporary:
        work = Path(temporary)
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
        support = work / "root/support"
        support.mkdir()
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
        shutil.copy2(candidate / "source-snapshot.tar.gz", source)
    sums = args.output / f"{name}-SHA256.txt"
    sums.write_text("".join(f"{installers.sha256(p)}  {p.name}\n" for p in (download, source)))
    print(json.dumps({"download": str(download), "source": str(source), "checksums": str(sums),
                      "plugins": manifest["signature"], "installerSigned": bool(args.installer_identity),
                      "notarized": False}, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--installer-identity")
    try:
        build(parser.parse_args())
    except (ValueError, OSError, KeyError, subprocess.CalledProcessError) as error:
        print(str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
