# Sattari Audio Licensing

## Distribution Is Pending Review

### Owner direction recorded October 11, 2026

The owner confirmed: **"Open-source distribution is planned"** and authorized
signing and notarizing the Mac packages. Preparation therefore follows the
open-source dependency path: JUCE's AGPLv3 option and Rubber Band's
GPLv2-or-later option where linked. No commercial-license entitlement is claimed.
The project's existing GPLv3 text and each dependency's separate terms remain
intact. This restores the owner-direction record from commit `ce21d67`; it is
not a completed artifact-specific distribution review or a relicensing change.

For every released binary, provide complete matching corresponding source,
build scripts, dependency revisions and applicable notices alongside the binary.
Check optional runtimes, models and SDKs against the exact enabled build rather
than assuming one inventory covers all products. Public distribution remains
subject to these artifact-specific checks and native acceptance gates.

The repository's `LICENSE` currently contains GPLv3. It has not been changed.
The earlier statement that GPLv3 alone covers the pinned JUCE version was
incorrect: `third_party/JUCE/LICENSE.md` describes JUCE 8 modules as dual-licensed
under **AGPLv3 or the commercial JUCE license**. See the upstream
[JUCE license](https://github.com/juce-framework/JUCE/blob/8.0.12/LICENSE.md) and
[JUCE 8 agreement](https://juce.com/legal/juce-8-licence/).

Do not treat this file, a successful build, or an included source archive as
approval to distribute. Apply the recorded open-source direction and review the
exact combined distribution before external beta or sale.
This includes any necessary permission to change the project's license; no
relicensing has been performed here.

### Engineering review: Sattari Tuning Alpha 0.1.0-alpha.1 (2026-12-10)

Scope: the Auto Pitch and POLY Mac plugins of candidate 20261210.1 only, offered
free of charge under the owner's recorded open-source direction. The owner asked
for this download to be published on thecreatingco.com on 2026-12-10.

| Item | Finding |
|---|---|
| Combined terms | This project's GPLv3 code is combined with JUCE under its AGPLv3 option, which section 13 of both licenses permits. JUCE parts stay AGPLv3. |
| Rubber Band | Used under "version 2 or later", taken as version 3. |
| ONNX Runtime, CREPE model, VST3 SDK | MIT; notices included. |
| ARA SDK | Apache 2.0, compatible with version 3; notices included. |
| Jost, Lucide | OFL 1.1 and ISC; notices included; the font is not sold on its own. |
| Corresponding source | The exact frozen source, dependencies and build scripts are offered beside the download and matched by SHA-256. |
| Extra restrictions | None: no EULA, activation or paid terms. |

This records an engineering check, not legal advice. It does not cover other
products, a paid release or a later build with different dependencies.

## Dependency Inventory

| Dependency | Upstream terms / notice | Distribution action |
|---|---|---|
| JUCE 8 | `third_party/JUCE/LICENSE.md`: AGPLv3 or commercial | Confirm chosen license and corresponding obligations |
| JUCE bundled SDKs, codecs and fonts | VST3, AudioUnitSDK, FLAC, Ogg/Vorbis, JPEG, PNG, zlib, HarfBuzz, SheenBidi | Preserve their separate notices; the top-level JUCE license is not a substitute |
| Rubber Band | `third_party/rubberband/COPYING`: GPLv2-or-later or commercial | Confirm terms for products linking it, including Auto Pitch |
| ONNX Runtime | Pinned SDK `LICENSE` and `ThirdPartyNotices.txt` | Include both notices when shipping its runtime |
| CREPE-tiny model | `plugins/auto-pitch/models/CREPE-LICENSE.txt` and `model-release.json` | Include provenance and license; verify embedded model hashes |
| Lucide assets | `assets/icons/LICENSE.lucide` | Preserve the notice |
| Jost typeface (Auto Pitch and POLY editors) | `plugins/auto-pitch/assets/jost/OFL.txt`: SIL Open Font License 1.1; source and version in the README beside it | Include the license wherever the plugins are distributed; do not sell the fonts on their own |
| JUCE-bundled dependencies | Listed in `third_party/JUCE/LICENSE.md` | Preserve applicable upstream notices |
| ARA SDK, when enabled | Notices in `third_party/ARA_SDK` | Include applicable terms for the exact enabled SDK |

Commercial JUCE licensing does not by itself settle Rubber Band, model, SDK,
or other third-party obligations. Consult the exact upstream texts and obtain
qualified advice on the chosen distribution model.

## Release Requirements

- Record the approved licensing decision for the exact candidate and dependencies.
- Preserve upstream notices and include all notices for linked or embedded assets.
- When applicable, provide complete corresponding source for the exact binaries,
  including local modifications, build scripts, and dependency versions.
- Do not add a restrictive EULA that conflicts with applicable open-source terms.
- Review JUCE compile-time branding/splash settings under the chosen license.

Developer ID signing and notarization establish platform trust, not license
compliance. Until this review is recorded, packages are internal candidates and
public distribution remains blocked.

This is an engineering release checklist, not legal advice.
