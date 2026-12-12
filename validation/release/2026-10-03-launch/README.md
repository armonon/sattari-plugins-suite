---
type: launch-readiness-report
date: 2026-10-03
candidate: consolidated-suite-rc3
status: prepared-not-fully-qualified
truth_label: internal validation only; public launch is not approved
---

# Consolidated Suite RC3

The current macOS candidate contains **16 native plugins, 47 format bundles and
the universal Sattari Hub**. It is Developer ID-signed, but **not notarized or
approved for public distribution**. No installed plugins were replaced, DAWs
closed, Git changes committed/pushed, downloads published or website deployed.

The build preserves the dirty working tree based on
`204396586ea633fcf4973ff7a807f5e3e79506f8`. The frozen source inventory, not that
commit alone, identifies the tested source. Later documentation/testing files in
this report directory are separate from native product build inputs.

## Completed Checks

| Check | Result |
|---|---|
| Current native formats | 16 AU, 16 VST3, 15 standalone bundles built for arm64 and x86_64 |
| Native contracts | Fresh build; 143/143 pass, each tested executable hashed |
| Boolean recall regression | 16/16 factories pass on arm64 and 16/16 through Intel Rosetta |
| Actual VST3 validation | 32/32 architecture runs pass pluginval strictness 10 |
| macOS signatures | Developer ID signing and strict verification pass for all staged bundles and Hub |
| Neural deployment | Auto Pitch runtime embedded; portable dependencies and model provenance checked |
| Standalone metadata | Microphone purpose strings and signed audio-input entitlements checked |
| Packaged Hub | 57 safety checks per architecture; all 16 current products available offline without repository fallback |
| Packaging tools | 32/32 Python tests pass; catalog/branding synchronization passes |
| Website | Eight responsive page checks pass at 320, 390, 1440 and 1920 pixels |
| Artifact integrity | All 538 staged files and 6,083 source snapshot entries match recorded hashes |

Rosetta execution is not physical Intel Mac acceptance. AU bundles were built
and signed, **not auval-tested**. Standalones were built and signed, not accepted
against real audio hardware. Fixture installer tests are not clean-machine or
DAW acceptance. Windows CI has been prepared, **not executed** for these inputs.

## Recall Defect Fixed

RC2 failed Intel VST3 validation because Sub Conjurer's Sub Only switch could
retain a fractional host value after preset restoration. A deterministic real
processor regression reproduced four failed checks before the fix; all eight
pass afterwards. Current binary controls now use the canonical suite Boolean
parameter type. IDs, parameter order, ranges, defaults and state formats were
preserved. Equivalent real-factory regression contracts cover every launch plugin.

RC1's interrupted evidence and RC2's failure logs remain in the build tree;
neither was relabeled a passing candidate.

## CI Follow-Up

Rechecking the last remote CI run exposed a focused Key job failure:
`ninja: error: unknown target 'SattariSongKeyEstimatorContract'`. That contract is
registered by the root CMake project, but the job configured only `plugins/song-key`.
The workflow now configures the root with installation disabled and builds only
Key's format targets, then its existing estimator/render tests. A fresh local tree
built all three Key formats and both test executables; estimator and render smoke
passed 2/2. Workflow YAML and shell syntax checks and all 32 packaging-tool tests
also pass. At this October 3 checkpoint, remote CI had not rerun or been pushed.

October 5 follow-up: the owner authorized native Windows CI from this Mac. The
release source was frozen on `codex/release-readiness-windows-2026-10-05` at
`c134d0d090eabc70db987e0d7dc50197ff0077be`, leaving local and remote main untouched.
GitHub run `37387650307` refused to start either runner because of failed account
payments or a spending-limit restriction. No Windows tests ran and no pass is
claimed. See `validation/release/2026-10-05-windows-ci/README.md` for the exact
annotation and retry commands. RC3's existing Mac artifacts remain unchanged.

At 00:00 UTC October 6 (October 5 locally), the owner confirmed updating the
Actions budget. A job-specific Windows retry started runner `112037797531` and
began dependency setup. The billing block is cleared; qualification remains
pending until actual native tests and staged-binary validation finish. No Mac
build was requested as part of that retry.

This changes only `.github/workflows/ci.yml` relative to RC3's frozen source inputs.
No product DSP or packaged binary changed. RC3 and its hashes below remain intact;
the next approved source freeze must include this workflow correction and receive
matching qualification evidence. The focused job disables ARA and ONNX and is not
a replacement for the production-capability consolidated qualification workflow.

## Candidate And Evidence

Prepared folder:
`build/launch-packages/Sattari-Suite-macos-universal-rc3.prepared/`

No final release ZIP was created. The prepared manifest explicitly records
`publicReleaseApproved=false`, `auValidated=false` and `notarized=false`.

| Artifact | SHA-256 |
|---|---|
| manifest.json | `7cf67d85d80f844381931de50dbe1810955b5946b18894d48e9614e73d873548` |
| source-snapshot.tar.gz | `7e78c843485d16b944279396788199e2ce620170d793fdf58d2d643a3ef8f5f0` |
| source-inputs.json | `b52a1af75fe68de5144dfbeb878793c69f892ee5b3c35b51f01fcd54f0ec8d3d` |

Full command logs and contracts are in `build/local/launch-qualification-rc3/`
and the candidate's `Validation/` folder. The source snapshot contains exact
project build inputs and SDKs; it does not certify complete corresponding-source
obligations for prebuilt dependencies. Owner licensing review is still required.

## Listening Preparation

Six cleared recordings produced twelve current Natural/Hard renders without
reported clipping. Raw recordings/renders stayed outside Git. Eighteen anonymous,
level-matched files are ready locally in:
`/Users/lillypad/Desktop/vocal test/suite-rc3-listening-2026-10-03/`

The factory latency probe measured 2,885 samples for both styles at both 44.1 and
48 kHz, identically on both architectures. Comparisons remove that reported delay
from processed audio and crop the matching dry tail to a common valid window.
No missing tail is synthesized. RMS matching, equal dimensions, finite/non-silent
audio and -1 dBFS peak headroom were checked. Fresh set/condition ordering is
randomized. Input, renderer, library and preparation hashes are recorded locally.

**Scores are blank.** Do not open either `KEY-DO-NOT-OPEN.md` or
`KEY-SEED-DO-NOT-OPEN.txt` until scoring is complete. These offline comparisons do
not approve realtime behavior, DAW delay compensation or competitive parity.
Royal Chain, Mix and representative Modular chains need their own listening verdicts.

## Launch Holds

1. Confirm the JUCE/licensing arrangement and review all exact dependency notices.
2. Complete the now-running native Windows qualification on the frozen CI branch
   and inspect matching artifacts; no public release or main change.
3. Close DAWs and approve temporary AU candidate installation/restoration, then
   complete Logic/Ableton/FL acceptance and legacy-session migration checks.
4. Set up Apple notarization credentials in Keychain. A Developer ID Installer
   certificate is additionally needed only if the final distribution uses a PKG.
5. Provide a Windows signing path and verify runtime prerequisites, install,
   update, rollback and uninstall on clean supported Windows machines.
6. Complete human listening and clean-machine macOS installation/update/removal.
7. Freeze the approved final source/artifact, then verify Gatekeeper, storefront
   downloads, checksums, matching Hub feed, support and refund policy.

The detailed envelope and per-product acceptance requirements remain in
`docs/launch-readiness.md`. A rebuild creates a new candidate and requires fresh
matching evidence; previous green results cannot approve changed binaries.
