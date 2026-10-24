# Exact-notice recovery and remaining distribution questions

Engineering review, 2026-10-24. This does not choose a license, change project terms, accept an agreement, or approve distribution.

## Established identity

All 17 recovered files match two historical records: the RC3 package file manifest and `Validation/source-inputs.json`. The source inventory itself hashes to the manifest's `b52a1af75fe68de5144dfbeb878793c69f892ee5b3c35b51f01fcd54f0ec8d3d`. The recorded project revision was `204396586ea633fcf4973ff7a807f5e3e79506f8` with uncommitted inputs. Recovery establishes those file bytes, not a clean Git revision or a match to every later binary.

JUCE is recorded at `29396c22c93392d6738e021b83196283d6e4d850` / 8.0.12. ARA pins are SDK `e723ce48a917b1ce2d7851c78e468f36b51ea151`, API `d8a3d608e5243255aea40b1d40654d3b2c66af71`, Library `ac1beaa7a3b58c8b970628c40c8fe823f8bec573`. Rubber Band is vendored and locally modified; an exact upstream commit was not established, so file hashes and local modifications must remain part of provenance. ONNX Runtime's recorded binary SDK is universal macOS 1.22.0.

## Terms actually observed

| Component | Exact recovered evidence | Release consequence / unresolved item |
|---|---|---|
| JUCE 8.0.12 | `JUCE/LICENSE.md` states AGPLv3 or commercial JUCE licensing | Owner must identify the actual arrangement. Project `LICENSE` remains GPLv3; notice recovery does not resolve the combined terms or authorize relicensing. Source and any chosen commercial entitlement must be reviewed against the exact artifact. |
| Rubber Band | `COPYING` is GPLv2 text; preserved BQResampler source header expressly permits version 2 or later, or a valid commercial license | Retain license, copyright, modified-source provenance and build inputs. Owner must confirm the distribution path and any commercial rights. Do not infer version eligibility from the filename alone. |
| JUCE's VST3 SDK | Exact `LICENSE.txt` is MIT, copyright Steinberg 2025 | Retain copyright and permission notice. This particular dependency is not inferred to use an older proprietary SDK license. |
| AudioUnitSDK and ARA API/Library | Apache 2.0 license texts; ARA SDK NOTICE preserved verbatim | Preserve licenses, applicable attributions/NOTICE and modification notices. Confirm the actual components included in the release. No trademark permission is inferred. |
| ARA SDK optional/example dependencies | SDK NOTICE describes cpp-base64, pugixml, ICST AudioFile, and optional older VST3/JUCE/CoreAudio packages | Their inclusion and exact separate licenses remain unverified because the full SDK source tree is absent. Do not apply JUCE's MIT VST3 notice to a different optional SDK. |
| FLAC, Ogg/Vorbis | Exact bundled codec notices plus libvorbis COPYING | Retain the distinct attribution/disclaimer texts with the applicable source/binary distribution; bundled notice presence alone does not prove all linked components are covered. |
| JPEG | Exact bundled README includes the IJG terms | Preserve this text and required product/documentation acknowledgments; do not relabel it as MIT/BSD based on package familiarity. |
| PNG, zlib | Exact license texts preserved | Preserve notices and origin/modification attribution required by their texts. zlib notice refers to JUCE_CHANGES.txt; that source-change record remains absent with the SDK tree. |
| HarfBuzz and SheenBidi | Exact separate COPYING/LICENSE texts | Retain their own notices; top-level JUCE license is not a substitute. |
| ONNX Runtime 1.22.0 | MIT LICENSE and exact ThirdPartyNotices.txt | Both restored. The first was absent from the stage Notices folder but recovered from its hash-matching Hub Legal copy. Prebuilt runtime attribution is restored; complete build/source coverage is not established. |
| CREPE and Lucide | Existing source-copy license/provenance files remain unchanged | Recheck exact embedded model and asset hashes against any final binary. This phase did not validate model redistribution beyond preserving the recorded files. |

Primary sources consulted corroborate the license-family findings: [JUCE 8.0.12 license](https://github.com/juce-framework/JUCE/blob/8.0.12/LICENSE.md), [JUCE 8 agreement](https://juce.com/legal/juce-8-licence/), [Rubber Band licensing](https://breakfastquay.com/rubberband/license.html), and [Apache 2.0](https://www.apache.org/licenses/LICENSE-2.0). No agreement was accepted. GNU's AGPL page/text fetch timed out; no independent legal compatibility conclusion is claimed from that failed fetch.

## Corresponding-source gap remains concrete

The original restored source contains 0 of 4,377 recorded JUCE files, 3 of 157 Rubber Band files, 0 of 748 ARA SDK files, and 0 of 30 ONNX SDK files from the RC3 source inventory. These counts describe this restored location, not the entire Mac. Recovery adds notice files only to the isolated candidate. Full dependency source, local modifications, build scripts/toolchain inputs, prebuilt-component source obligations and the exact final artifact relationship still need verification. A source inventory hash is not the missing source itself.

No binary or installer was made. The source-only test copy is not a complete corresponding-source distribution. Existing public-release, signing, notarization and named-host gates remain blocked.

## Smallest owner decision

Confirm the actual JUCE 8 and Rubber Band licensing arrangement for these products, with existing entitlement evidence if commercial, or explicit permission to prepare a reviewed open-source distribution plan. This is not a request to buy a license, accept new terms, change the project license or publish. Separate approval remains necessary for G Funk seal repair.
