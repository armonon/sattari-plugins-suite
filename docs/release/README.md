# Releasing Sattari Songboard (macOS)

Checklist to follow: [BEFORE-RELEASE.md](BEFORE-RELEASE.md).

One script does it: `scripts/release_stemdeck.sh`. It builds, runs the contract
gates, stages the app/AU/VST3, embeds ONNX Runtime, signs everything inside out
with the hardened runtime, audits what will ship, notarizes and staples the
bundles, builds a signed .pkg (app + AU + VST3, each optional), notarizes and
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

Three notarizations run (bundles, pkg, dmg). Each usually takes 2 to 15 minutes.

## Choosing the AI models

`--models` takes any of `demucs`, `scnet`, `beat`, `key`, or `none`. Default: all four.

```bash
scripts/release_stemdeck.sh --models scnet,beat,key
```

What each one costs when left out, and the licence questions:
[MODEL-LICENCES.md](MODEL-LICENCES.md). `audit.txt` lists every model as present or
left out.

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

Audit of the current build: [songboard-release-audit-2026-12-12.md](songboard-release-audit-2026-12-12.md).
