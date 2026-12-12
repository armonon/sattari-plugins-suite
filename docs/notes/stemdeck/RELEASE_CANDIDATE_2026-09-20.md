# StemDeck release-candidate hardening — 2026-09-20

Status: release hardening performed; **not approved for public release**.
This supplements, rather than replaces, `RELEASE_TODAY_2026-09-19.md`.
No deployment, push, commit, customer installation, or notarization was performed.
Both repositories already contained user changes; those were preserved.

## Completed this pass

- Finished the previously interrupted clean build directory, compiling and linking
  universal Standalone/AU/VST3 and the entire contract suite. All 39 contracts
  passed in 98.72 seconds. This was completion of the September 18 clean-build
  directory, not deletion and recreation of that directory today.
- Recording-health contract measured processor construction at 48.827 ms with
  330 parameters. Its child deliberately exits without destructors and leaves a
  readable checkpointed WAV. This is recorder recovery evidence, not a complete
  installed-app power-loss test.
- Browser final source: lint, type-check, all **248 tests / 28 files**, and production
  build pass. Latest full run took 53.00 seconds; production build 4.79 seconds.
- Two actual production-preview recordings downloaded and strictly decoded:
  AAC, 48 kHz stereo, 23.443625 and 32.888125 seconds; sample peaks -39.5 and
  -53.7 dBFS. Both contain the quiet synthetic source, with no decoder errors.
  `verify-studio-recording.mjs` reproduces this gate and rejects invalid audio.
  This clears the previous malformed-Opus blocker for the tested browser using
  AAC; other browser/codec combinations still need their own recordings checked.
- Browser portable backup contains the source and first recording, 138 BPM,
  trim-in 1 second, and two notes. Reload restored tempo and trim. Both takes
  remain in the library. No user music was used in these checks.
- Corrected stable deck ID assignment (the previous assignment was mistakenly
  in arrangement normalization). Added a duplicate/foreign-ID regression.
- Reject damaged nested cue, stem-FX, arrangement and automation settings before
  replacing a project; added malformed-data and legacy-shaped-data tests.
- Repaired the mobile Tools panel's horizontal overflow. Visually verified the
  390×844 production UI, including tempo/key, Tools and arranger. This is not
  a physical mobile-device or screen-reader certification.
- Removed the redundant StemDeck build from the native CI matrix: the complete
  dedicated StemDeck job already builds its formats and contracts. Web deploy
  now downloads the build artifact that passed tests instead of rebuilding it.
- Signed release CI now requires an approved HTTPS model archive plus SHA-256.
  Provisioning writes only the three named regular files, rejects bad checksums,
  duplicates, missing weights and links; three Python tests pass. Model licensing
  and provenance approval remain the owner's responsibility.
- Enabled and built model bundling locally; compared all three model files
  byte-for-byte with each of the three staged formats. Staged app passes helper,
  architecture, model, ONNX runtime and ad-hoc signature validation.
- Removed pipefail/early-grep races from runtime packaging. Release validation
  explicitly requires the models when bundling is requested. Signing CI cleans
  up its temporary keychain and certificate even after failure.
- Added an opt-in paced RT test with callback p50/p99/max measurements and a
  dropped-buffer/deadline check, keeping the default allocation contract intact.

## Final rebuilt native revision

After both audio-thread cleanup fixes, all **39/39 contracts pass in 50.41 s**.
The default full-processor test exercised 3,000 blocks and 17,142 concurrent
channel mutations with zero instrumented C++ allocations/deallocations, zero
silent blocks and finite output. Callback p50 was 0.149292 ms, p99 1.06937 ms,
max 3.53513 ms. These are one run's measurements, not a controlled speedup
comparison. The deterministic beat-grid replacement and snapshot-lifetime
regressions pass. Latest constructor measurement: 29.365 ms / 330 parameters.

All three formats were rebuilt and restaged after these fixes. Local QA uses
Release, universal arm64/x86_64, ONNX ON, models ON and product/test LTO OFF;
the signed release script's configuration must still be qualified in release CI.
Staged app executable SHA-256:
`84fa6a64e8eb8cf38b3158ec252eea5d5d50d722108d0dd3de18568aba438c5d`.

Additional final evidence: `/tmp/stemdeck-20260920-final-rebuild.log`,
`/tmp/stemdeck-20260920-final-contracts.log`,
`/tmp/stemdeck-20260920-soak-final.log`.

The final staged VST3 passes pluginval strictness 5. All 12 native render
scenarios pass again, and the capture/edit/retime/export demo returns
`VERTICAL_SLICE_OK`. Evidence: `/tmp/stemdeck-20260920-pluginval-final.log`,
`/tmp/stemdeck-20260920-renders-final.log`,
`/tmp/stemdeck-20260920-session-demo-final.log`. The 1024×630 master dock and
desktop arranger images were inspected visually; full accessibility remains a
separate gate. The temporary browser QA tab and its preview server were closed.

### Final paced-test outcome: NOT PASSED

After both fixes, the 120-second paced test rendered 11,250 blocks during 81,733
channel mutations. Instrumented allocations **0**, deallocations **0**, silent
blocks **0**, non-finite samples **0**. The combined dropped-buffer/deadline
counter increased by **1**; measured maximum callback time was **14.4823 ms**
against a **10.6667 ms** budget (p50 0.306 ms, p99 1.29871 ms). This confirms one
over-budget callback in this synthetic run; it does not demonstrate an audible
dropout on a physical interface. The test does not use a device's real-time
audio callback scheduling. Wall time 122.84 s, user CPU 9.01 s, system CPU 3.34 s,
maximum RSS 984,006,656 bytes. Other user apps/tasks were still active, and were
not terminated. No threshold was relaxed. The final pass is therefore **not a
live-performance timing sign-off**, despite the functional and heap-safety passes.

## Performance gate finding — not waived

The 120-second paced test rendered 11,250 blocks while adding/removing channels
62,974 times. It had zero audio-thread allocations, zero silent blocks and zero
non-finite samples, but **failed the combined dropped-buffer/deadline counter
assertion**. Callback p50 = 0.33725 ms, p99 = 1.68058 ms, max = 12.5484 ms;
the 512-frame/48 kHz block budget is 10.6667 ms. `/usr/bin/time` reported 124.20 s
wall time, 10.58 s user CPU, 3.52 s system CPU, and 976,617,472 bytes maximum RSS.
These are synthetic processor-harness figures, not GUI app profiling or proof
of a memory leak. Other applications/builds were active; the maximum callback
duration exceeds budget, but this alone does not establish the source of delay.
The stricter test remains failing evidence, not a relaxed threshold or a pass.
Repeat on a quiet machine and investigate any remaining misses before signing
off live-performance reliability.

Further investigation exposed an independently reproducible real-time bug:
the old guard checked `new` but not `delete`. The expanded guard counted **2,661
audio-thread heap deallocations** during a 3,000-block run. `ChannelGraph` retained
only the immediately previous snapshot, so rapid publications could leave the
audio callback as the final owner. The fix retains retired snapshots until their
readers have released them, and reclaims them on the publishing thread. A
deterministic lifetime regression checks both retention and eventual collection.
This fixes real callback work; it does not prove all observed timing misses had
the same cause. Post-fix results are recorded below when completed.

Repeated checks then isolated a second source: `TrackDeckBody::PublishedGrid`
was freed when the render body replaced its held beat grid. Its publisher now
retains retired grids until readers release them. The allocation/deallocation
contract also deliberately publishes and consumes 12 different tempo grids,
so this path is exercised independently of background-analysis timing. The
release scripts now require the paced stress gate before packaging.

## Evidence

- Native build: `/tmp/stemdeck-20260920-fresh-build.log`
- Native contracts: `/tmp/stemdeck-20260920-contracts.log`
- Model configure/build: `/tmp/stemdeck-20260920-model-{configure,build}.log`
- Paced RT test: `/tmp/stemdeck-20260920-soak.log`
- Staged QA bundles: `/tmp/stemdeck-20260920-stage.MAlz7r/`
- Browser gates: `/tmp/stemdeck-20260920-web-{lint,types,tests,build}.log`
- Synthetic portable export: `/Users/lillypad/Downloads/release-qa-fixture (1).sattari`
- Synthetic downloaded recordings: `/Users/lillypad/Downloads/Release QA fixture take 1.m4a`
  and `/Users/lillypad/Downloads/Release QA fixture take 2.m4a`

The staged artifacts are QA bundles, **not signed customer installers**. Temp
paths are local evidence, not durable CI artifacts. Native base commit is
`7af4feb58cec6b2bd7d5772d4dacd84d655e2eb8` plus the uncommitted working tree.

## Remaining release gates

1. Developer ID Application/Installer identities and notary credentials. Only an
   Apple Development identity is available here. Configure secrets securely;
   do not paste passwords or private keys into chat.
2. Run the changed CI workflows remotely and install the resulting signed,
   notarized package on a clean supported Mac. Verify Gatekeeper and launch
   without this repository or its cached runtime/models present.
3. Exact AU validation in an isolated account; do not certify the older installed
   AU or overwrite the user's existing plugin as a side effect of building.
4. Extended real-media/hardware musical testing: audio/MIDI unplug/reconnect,
   cue routing, low buffers, actual third-party helper crashes and recovery,
   multi-hour recording, sleep/resume, and customer legacy projects.
5. Full screen-reader audit and physical Safari/iOS/Android/Chrome recording and
   export checks. Browser recordings do not yet have durable active-take crash
   journaling; piano sketches still have no playback scheduler. Keep browser
   release explicitly beta and do not advertise native DAW/MIDI/plugin parity.
6. Two moderate production dependency advisories remain in React Router. The
   reported fix is a major router upgrade and requires a separate route/auth
   regression pass. No high/critical production advisories in today's audit.
7. Freeze/review/commit the release source, approve model distribution rights,
   preserve exact corresponding source and notices, and tag the tested release.

## Hands-on acceptance sequence

Use a disposable copied set: import real tracks → cue to headphones → mix and
seek → change tempo/key → play MIDI/input with an effect → record at least one
full set → edit/undo in Arrange → save/reopen → export → listen to the entire
export in a separate player. During a separate copied take, unplug/reconnect the
interface and test abrupt exit/recovery. Do not run fault injection against your
only copy of a performance or an irreplaceable recording.
