# StemDeck release evidence — September 18–19, 2026

## Release status: NOT READY for a paid public release

This is a targeted reliability pass, not certification of every feature. Native
code is in `/Users/lillypad/Projects/StemDeck copy`; the browser implementation is
in `/Users/lillypad/Downloads/sattari-custom-site/site`. Both working trees include
pre-existing changes. Nothing was deployed, pushed, installed over the user's app,
or submitted for notarization by this pass.

## Product and release boundary

- Native: JUCE/C++20, standalone macOS app, AU and VST3; universal arm64/x86_64
  artifacts, ONNX Runtime 1.22.0, neural build macOS floor 13.3. Session events,
  XML project state, media references, recovery files and portable packages.
- Browser: React/Vite/Tone.js. Audio assets in IndexedDB, session metadata in
  localStorage, portable JSON/audio exports. Four-deck browser engine, not the
  native DSP engine and not feature-equivalent to the native arranger.
- Website server functions: Netlify/Stripe/staff authentication. Automated tests
  cover mocked payment, inventory, authorization and recovery behavior; live
  credentials and real purchase/delivery flows were not exercised.
- The repository's own licensing checklist requires LICENSE/upstream notices
  and access to the exact corresponding source. A release source tag is still
  required; no licensing clearance for bundled neural weights is assumed.

## Critical journey matrix

| Journey | Evidence | Limit / remaining gate |
| --- | --- | --- |
| Install and launch | All three native formats rebuilt incrementally; staged app validates embedded runtime, signature, helper and architectures | Fresh full build interrupted under extreme load; signed installer, clean-account launch and Gatekeeper NOT VERIFIED |
| Import and replace audio | Native load-race contracts; browser synthetic project import/playback; regression retains old source on decode failure | Large real-world libraries and every codec NOT VERIFIED |
| Live transport / output | Browser real master meter responds to synthetic tone; native RT/audio/render contracts | Hardware audition, unplug/reconnect, aggregate interfaces and long-session dropout behavior NOT VERIFIED |
| Record and recover | Browser take saved and included in portable backup; transaction-abort and rapid-click regression tests; native recording-health contract | Browser force-quit during an active take is not durable recovery; physical disk-full and force-quit recording drill NOT VERIFIED |
| Save / reopen / migrate | Browser reload retained 138 BPM, trim-in 1 s, two notes and a take; native v1/future/wrong-root project contracts | Real customer legacy sets and every malformed nested field NOT VERIFIED |
| Arrange / undo / redo | Browser trim undo/redo exercised; arrangement/automation component tests; native arrangement and replay-hash contracts | Browser piano sketches have no playback scheduler; native plugin-effect replay parity remains limited |
| Portable export | Downloaded browser project inspected: two embedded assets, exact edited metadata, recorded take; native session demo exports at 124/128 BPM | Browser exports are not native sample-accurate offline bounces; interrupted/very large exports NOT VERIFIED |
| MIDI / pads / inputs | MIDI/PDC/channel contracts; pad load/replacement tests | Physical MIDI/audio input and mobile permissions NOT VERIFIED |
| Plugin hosting | Exact staged VST3 passes pluginval strictness 5; helper now copied to all three formats | Exact new AU host validation, real helper crash injection, broad third-party matrix and sandbox feature parity NOT VERIFIED |
| Small screens / accessibility | 12 native render scenarios pass, including 1024×630; phone viewport inspected and tempo/key overlap corrected | Real iPhone/iPad/Android, screen readers, touch gestures and rotation NOT VERIFIED |
| Security / commerce | Dependency audit, source inspection, staff/payment function tests | Live Netlify environment, checkout/webhook/delivery, source-history secret scan NOT VERIFIED |
| Stress / performance | 3,000 native blocks during 11,762 channel mutations; no RT allocations/silent blocks/non-finite samples | Controlled CPU/GPU/RSS/frame-time profiles, multi-hour soak and clean cold/warm app startup NOT VERIFIED |

## Fixes made

### Persistence and recording

- Tempo was a dependency of the browser project-hydration callback, so changing
  tempo could restore the project again. Hydration now receives tempo explicitly;
  the regression checks that changing tempo does not reload the saved project.
- Piano sketches were omitted from autosave; they are saved and restored now.
- IndexedDB success was reported on request success, before transaction commit.
  Writes now wait for commit and report aborts; imported assets are validated
  before a single transaction and remapped to fresh IDs to protect existing sets.
- Portable export silently omitted missing assets. It now fails with an explicit
  repair message instead of declaring an incomplete backup successful.
- Failed browser audio replacement destroyed the existing player first. New
  sources decode before replacement; superseded/disposed loads clean up their
  nodes. UI load guards prevent conflicting replacement/project operations.
- Record operations are serialized. Quota failure retains a recovery blob,
  requests an emergency download and offers retry/explicit backup confirmation.
  Active/pending/unsaved takes warn before page unload. MIME-appropriate filenames
  replace the unconditional `.webm` suffix.
- Project replacement resets arrangement undo/redo, cursor and automix state.
  Invalid/future project files are rejected; malformed local saves are preserved
  rather than replaced with an empty autosave. Native unrelated XML is rejected
  before clearing the current arrangement.

### Honest controls and focused UI repair

- Removed unwired browser buffer/rate/headroom selectors. Real output controls
  remain in the master panel, which reports the actual engine sample rate.
- Renamed browser “AI Split” to “Import stems”; unloaded stems no longer expose
  active mute/solo/FX/gain controls or fabricated stem waveforms.
- Pattern generation is labeled a sketch, not audio transcription. The piano
  sketch explicitly says it is not included in playback. This exposes a real
  product limitation; it does not implement a MIDI sequencer.
- Fixed the phone-width tempo/key overlap and constrained project tempo input.

### Packaging and dependencies

- StemDeck builds no longer automatically overwrite a user's installed AU/VST3.
- Fresh release-gate directories are non-destructive: an existing directory is
  refused rather than recursively deleted.
- AU validation refuses stale/mismatched installed artifacts instead of silently
  certifying an older plugin with the same component ID.
- Signed-release CI now fetches the vendored ONNX Runtime. Nested plugin-helper
  executables are signed before their enclosing bundles; release bundles include
  the project's and dependencies' license notices.
- Helper executable is bundled with AU and VST3 as well as standalone. App
  validation checks its signature and matching architectures.
- Opt-in model packaging now includes key, beat and separation weights in all
  three formats and fails if requested weights are missing. Model packaging is
  OFF for development builds. The signed-release script now requires the weights
  by default when ONNX is enabled; an intentionally model-free edition must be
  explicitly selected. CI still needs approved weights provisioned before release.
- Safe dependency patches include Vitest 3.2.7 and qs 6.16.x. Audit after update:
  zero high/critical findings, five moderate findings (two in production,
  React Router and its dependent package). No forced major framework upgrade.

## Completed measurements and checks

- Native incremental Release build: Standalone, AU, VST3, contracts, editor render
  and session demo completed. All **39/39 contracts passed in 325.55 s**.
- Synthetic native time-to-playable: 30 s track **46.4 ms**; 120 s **14.4 ms**;
  300 s **61.9 ms**. These are contract measurements under load, not app startup.
- Native session demo: 29 events/two tracks; export durations **34.8387 s at
  124 BPM**, **33.75 s at 128 BPM**, reported **−15.6 LUFS / −3.1 dBTP**.
- Exact staged VST3: **pluginval strictness 5 SUCCESS**.
- Staged app: bundle validation passes; ad-hoc signing only, not Developer ID.
- Native editor: **12/12 render scenarios**; small master dock and arranger images
  were also inspected visually.
- Browser initial post-fix run: **234/234 tests**, lint, TypeScript check and
  production build passed. Initial production build took **10.60 s**. Subsequent
  final-change validation is recorded in the final report, not inferred from this
  earlier green run.
- Browser production journey produced a downloaded portable project with an
  8-second WAV source and a 9.48-second, 48 kHz stereo Opus recording. Exported
  metadata correctly retained tempo, trim and notes. Strict decoding revealed a
  malformed trailing Opus packet; explicit supported-codec selection was added
  and requires the final production recording retest.
- No valid controlled before/after app CPU, GPU, memory, startup or FPS comparison
  was obtainable. Mac contention exceeded 7 GB swap and load averages above 200;
  the fresh native build was interrupted to reduce contention. A later green
  incremental suite is **not** evidence of a clean build.

## Minimum release blockers

1. Obtain Developer ID signing/notarization credentials and validate the actual
   installer on a clean supported Mac/account. No Developer ID identity was
   available on this machine. Do not distribute the ad-hoc QA bundle as a signed
   customer release.
2. Complete an uncontended fresh build/full suite, exact-AU validation, physical
   interface/MIDI/recovery checks, and an extended real-media recording soak.
3. Finish the final browser recording codec check; do not accept a take merely
   because a success notice appeared. Check the downloaded file's decoded audio.
4. Define the shipped browser feature boundary honestly: MIDI sketches are not
   audible arrangement tracks, imported stems are not built-in AI separation,
   and browser recording is not crash-journaled. If full DAW/live parity is the
   release promise, these are P1 omissions, not optional competitive extras.
5. Decide model delivery and review corresponding-source/notices requirements.
   Current staged artifacts do not contain the three neural model files.

No new marketing, redesign, deployment or roadmap work is part of this pass.

## Evidence locations

- `/tmp/stemdeck-release-native-contracts.log`
- `/tmp/stemdeck-release-pluginval.log`
- `/tmp/stemdeck-release-bundle-final.log`
- `/tmp/stemdeck-release-session-demo.log`
- `/tmp/stemdeck-release-renders.log`
- `/tmp/stemdeck-release-stage.ts3tcD/` (staged artifacts, demo audio, render PNGs)
- `/tmp/stemdeck-release-final-tests.log`, `-final-lint.log`, `-final-types.log`,
  `-final-build.log` (final browser revision)
- `/Users/lillypad/Downloads/release-qa-fixture.sattari` (QA export, synthetic media)

Temporary logs are evidence for this local pass, not a durable public release
manifest. Preserve the matching source and CI artifacts before distributing.

## Final validation caveat

A later full web run completed with 235 passes and one failing assertion in
1,678.17 seconds. The failure expected 192 synthetic stem bars from a fixture
with no loaded stems. The fixture now explicitly represents loaded stems and
retains the 192-bar density assertion; it was not changed to accept a broken
density control. The final focused regression run is
`/tmp/stemdeck-release-targeted-final.log`.

The final full web pipeline was interrupted under sustained host contention;
do not mistake the earlier 234-test green run for clearance of every subsequent
edit. Final lint/type/full-suite/build gates must be repeated together on the
same source revision in an idle environment. The recording codec retest was
blocked by browser command-dispatch timeouts and its synthetic-only tab was
closed. Codec correction, the latest recovery UI/guards, and the phone-layout
correction must not be called production-verified until retested.

Native final CMake configuration and release-workflow YAML syntax passed.

The focused final browser rerun was also stopped after several minutes without
a completed test-file result under the same contention. Its outcome is **NOT
VERIFIED**, not a pass. The temporary browser QA tabs were closed and the viewport
override reset. Final browser validation and the recording codec check must be
resumed in an uncontended session; the installed app and live site are unchanged.
