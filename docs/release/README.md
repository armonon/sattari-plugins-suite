# Releasing Sattari Songboard (macOS)

Checklist to follow: [BEFORE-RELEASE.md](BEFORE-RELEASE.md).

One script does it: `scripts/release_stemdeck.sh`. It runs the contract gates, then
takes the VST3, the app and the AU one at a time: builds it, embeds ONNX Runtime, signs
it inside out with the hardened runtime, audits it, notarizes and staples it, packs it
and cleans up. Then it builds a signed .pkg (app + AU + VST3, each optional), notarizes and
staples it, wraps it in a signed, notarized, stapled .dmg, and writes
`audit.txt` and `SHA256SUMS.txt` next to the outputs.

## One-time setup (owner only)

1. **Developer ID Installer certificate.** This Mac has a Developer ID
   *Application* certificate but no Developer ID *Installer* one. The
   "3rd Party Mac Developer Installer" certificate in the keychain is for the
   Mac App Store and cannot sign a .pkg for download. Create one at
   developer.apple.com > Certificates > "+" > Developer ID Installer, then
   double-click the downloaded .cer.
2. **Notary profile.** Make an app-specific password at appleid.apple.com
   (Sign-In and Security), then run this and paste the password when asked. It
   is stored in the keychain, never in the repo:

   ```bash
   xcrun notarytool store-credentials sattari-notary --apple-id <your Apple ID> --team-id NJBZDU7XZX
   ```

3. Check with `scripts/sign_preflight.sh`.

## Every release

```bash
export SATTARI_DEV_APP_ID="Developer ID Application: Armon Nasiri (NJBZDU7XZX)"
export SATTARI_DEV_INSTALLER_ID="Developer ID Installer: Armon Nasiri (NJBZDU7XZX)"
export SATTARI_NOTARY_PROFILE=sattari-notary
scripts/release_stemdeck.sh
```

Output: `build/releases/Sattari-Songboard-<version>/` with the .dmg (what you
upload), the .pkg inside it and beside it, `audit.txt`, notary logs and
`SHA256SUMS.txt`. The version comes from `project(VERSION)` in
`plugins/stemdeck/CMakeLists.txt`; `STEMDECK_RELEASE_VERSION` must match it.

The first codesign call may pop up a keychain prompt asking to let `codesign`
use the private key. That is yours to answer ("Always Allow" avoids it next time).

Five notarizations run (VST3, app, AU, pkg, dmg). Each usually takes 2 to 15 minutes.

## Choosing the AI models

`--choice a`, `b`, `c` or `d` picks one of the four release choices. `--models` takes any
of `demucs`, `scnet`, `beat`, `key`, or `none`. Default: all four models.

```bash
scripts/release_stemdeck.sh --choice b
```

What each one costs when left out, and the licence questions:
[MODEL-LICENCES.md](MODEL-LICENCES.md). `audit.txt` lists every model as present or
left out.

## Disk space

The script needs 8 GB free and stops if there is less (`STEMDECK_RELEASE_NEED_MB`). It
expects to use about **3 GB** at most for a universal release with all four models. That is an
estimate; no universal release has been run this way yet. It comes from these measured parts,
Apple silicon only, 2026-12-17:

| Choice | Most disk during packaging, above the built bundles | .pkg + .dmg kept |
|---|---|---|
| a | 2.8 GB | 1.9 GB |
| b, c | 1.2 GB | 0.9 GB |
| d | 0.3 GB | 0.2 GB |

A full run that also built each format (choice b, Apple silicon only, without the test
programs) used 1.7 GB at most, build folder included.

A universal dry run (choice a, with the gates) was started on 2026-12-17 and stopped
halfway through building the test programs, to free the shared build queue. By then its
build folder held 1.2 GB. It runs once more on the final merged code; its `### disk`
section in `audit.txt` gives the measured figure.

**Time.** On a Mac busy with other builds it managed about 100 of 1266 test-program build
steps per 30 minutes. Give the real release a quiet Mac.

The test programs add about 2 GB, and are deleted before packaging starts. Before this
change the plan asked for 25 GB. What saves the disk:

- Each format is built, packed and removed before the next one.
- Staged copies share their disk blocks with the originals (APFS copy-on-write).
- Test programs are built for this Mac's CPU only. `ctest` never ran the other half; the AU
  check still runs both.
- No compiler cache (`STEMDECK_RELEASE_CCACHE=ON` turns it on; the GitHub workflow does).

The script deletes only inside its own work folder and a build folder it created itself.
`--keep-build` keeps everything. `audit.txt` records the disk used at each step.

## Licence texts

Every bundle carries them in `Contents/Resources/Licenses`. The list is
`packaging/songboard/notices.txt`; the script stops if one is missing. To check alone:

```bash
scripts/third_party_notices.sh check
```

## Core ML stems

On by default (`scnet` in `--models`). The build needs Xcode in /Applications
and the model in `plugins/stemdeck/native/Models/`. The engine is in the Apple
silicon half only and is used on macOS 14 or later; Intel Macs and macOS 13 use the
ONNX stems. The floor stays 13.3, and the script stops if a build needs a newer
macOS than `STEMDECK_MAX_MACOS_FLOOR` (default 13.3). Set `STEMDECK_GATE_SONG` to a
real song to run `StemDeckNativeStems` as part of the gates; `audit.txt` says
whether it ran.

## Testing the AU

`scripts/check_au_uninstalled.sh "<path>/Sattari Songboard.component"` tests an AU
from its file. auval, pluginval and the AU half of `scripts/validate_plugin.sh` test
the installed copy, whatever path they are given. `CHECK_AU_ARCH=x86_64` tests the
Intel half under Rosetta.

## Without credentials

```bash
scripts/release_stemdeck.sh --dry-run
```

Runs every step except Developer ID signing, notarization and stapling. Output
is named `*-UNSIGNED-DRYRUN*`: never hand it to anyone. `--skip-build` reuses
artefacts; `--skip-gates` skips the contract suite and real-time soak (recorded
in `audit.txt`; do not use for a real release).

## What the installer does

- App to /Applications, AU to /Library/Audio/Plug-Ins/Components, VST3 to
  /Library/Audio/Plug-Ins/VST3. Each is a separate choice under Customize.
- Refuses macOS older than the binaries' floor (13.3) and non-matching CPUs.
- Removes old-named "Sattari StemDeck" copies in those three system folders,
  only if their bundle id is ours. Per-user copies are left alone.
- Restarts the AU registry so hosts see the new AU.
- Bundles are not relocatable: all three formats share one bundle id, and a
  relocatable package would install onto whichever copy it found first.

## Windows

Not a release. `.github/workflows/stemdeck-windows.yml` builds an unsigned x64 test
build (`songboard-windows-x64-unsigned`). There is no Windows installer, code signing or
SmartScreen step yet.

Audit of the current build: [songboard-release-audit-2026-12-12.md](songboard-release-audit-2026-12-12.md).
