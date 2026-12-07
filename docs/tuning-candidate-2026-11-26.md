# Auto Pitch / POLY candidate 20261126.2

Auto Pitch **0.5.2** and POLY **0.1.2** identify this internal candidate. Both
macOS bundles carry `SattariCandidateID=20261126.2` in Info.plist and expose
`SATTARI_CANDIDATE_ID` to their compiled code. These identities distinguish the
candidate from the older installed Auto Pitch 0.5.0 and POLY 0.1.0 bundles.
Neither the version increment nor freezing an archive approves a public release.

Candidate **20261126.1** (Auto Pitch 0.5.1 / POLY 0.1.1) is already frozen in
`deliverables/tuning-candidates` and must remain unchanged. Its quiet POLY
benchmark exceeded 64/128-sample callback budgets even with AutoKey disabled.
This new candidate targets the shared polyphonic CPU cost. Qualification must
include fresh CPU acceptance measurements and output comparison with those
immutable bundles, alongside the existing correctness, state and wrapper checks.
Optimization results are pending; a zero-allocation or successful test exit code
alone does not approve realtime performance.

The CPU changes retain the existing STFT size, overlap, analysis timing and
reported latency. The shared harmonic/percussive mask now maintains exact sorted
time windows and slides its sorted frequency window, avoiding repeated copying
and median selection for every bin. Finite magnitudes retain the same median
and smoothing equations; nonfinite magnitudes are sanitized before entering the
history. POLY retains mask history through the maximum 7 kHz tracking band plus
15 bins for the frequency-median neighborhood, regardless of the current High
Tracking setting. Every consumed mask weight keeps the same time/frequency
neighborhood and warm history when controls change; the full FFT and high-band
audio are retained.

POLY's companion mono tracker groups 16 independent YIN lags so the compiler can
vectorize them while retaining each lag's accumulation order. The normal frame
is converted exactly from float to double once into fixed stack storage for the
common loop. Original float tail/remainder expressions and the larger-frame
fallback are preserved. The monophonic correction path keeps its existing
arithmetic. Helper contracts check these changes against their reference
implementations; final bundle CPU and frozen-candidate output comparisons are
still pending.

For active polyphonic correction with whole-source Transpose off, preparation
now establishes the canonical reset state before playback. The first transport
start can reuse that pristine state instead of clearing all engines again inside
a small audio callback. The shortcut requires that eligible mode and the
remembered transpose setting still match. Processing any input (including
stopped monitoring or bypass) or restoring state invalidates the pristine flag.
Subsequent transport discontinuities still clear prior audio and analysis
history. Callback lifecycle, state and exact-bundle comparison checks must
validate this change before qualification.

The candidate corrects Extreme Live's stereo control scheduling: both channels
now receive pitch ratios on the same engine control grid, instead of updating
the follower only at the end of a 128-sample block. The expanded Live regression
checks identical-channel output, state/restart and realtime/offline parity across
all three profiles, including the 44.1 kHz grid boundary. Executed results belong
to the final qualification records; this is not independent-stereo listening
approval for vocals or POLY instruments.

The source tree can contain local edits and untracked implementation files. The
freezer hashes and archives those actual files, including the used JUCE,
Rubber Band, ARA and pinned ONNX SDK inputs. It does not rely on a Git patch to
recover untracked source. No unrelated changes are committed, and no plugin is
installed, published or substituted into a running DAW.

## Build and freeze

Finish source changes before `prepare`. Preparation records input hashes; any
later input edit invalidates the build/check sequence. Use a new preparation
directory after changing source. A frozen candidate identity is never overwritten.

Configure `packaging/tuning-candidate` in a separate build directory, with Release,
`SATTARI_COPY_PLUGINS_AFTER_BUILD=OFF`, `SATTARI_INCLUDE_STEMDECK=OFF`,
`BUILD_TESTING=ON`, `CMAKE_OSX_ARCHITECTURES=arm64;x86_64`, macOS deployment
target 13.3, required ONNX enabled from the pinned repository SDK, Rubber Band
selected, and Elastique, Signalsmith and AAX disabled. Record ARA configuration
and qualify its actual host workflow separately if offered. This focused wrapper
configures only Auto Pitch and POLY while preserving the root suite's
`plugins/auto-pitch` and `plugins/poly` binary layout. It avoids configuring the
other products merely to build four tuning bundles.

For example, with final source:

```sh
cmake -S packaging/tuning-candidate \
  -B /tmp/sattari-tuning-candidate-20261126/build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=13.3 \
  '-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64' \
  -DSATTARI_COPY_PLUGINS_AFTER_BUILD=OFF -DSATTARI_INCLUDE_STEMDECK=OFF \
  -DBUILD_TESTING=ON -DSATTARI_USE_ONNX=ON -DSATTARI_REQUIRE_ONNX=ON \
  -DONNXRUNTIME_ROOT="$PWD/third_party/onnxruntime-osx-universal2-1.22.0" \
  -DSATTARI_USE_RUBBERBAND=ON -DSATTARI_AUTOPITCH_PRINT_ENGINE=RUBBERBAND \
  -DSATTARI_USE_ELASTIQUE=OFF -DSATTARI_USE_SIGNALSMITH=OFF \
  -DSATTARI_AUTOPITCH_ENABLE_AAX=OFF -DSATTARI_AUTOPITCH_ENABLE_ARA=ON

python3 scripts/freeze_tuning_candidate.py prepare \
  --state /tmp/sattari-tuning-candidate-20261126/freeze-state-rc2

python3 scripts/freeze_tuning_candidate.py record \
  --state /tmp/sattari-tuning-candidate-20261126/freeze-state-rc2 \
  --label universal-build --kind build -- \
  cmake --build /tmp/sattari-tuning-candidate-20261126/build --config Release \
    --parallel 2 --target SattariAutoPitch_AU SattariAutoPitch_VST3 \
    SattariPoly_AU SattariPoly_VST3

python3 scripts/freeze_tuning_candidate.py record \
  --state /tmp/sattari-tuning-candidate-20261126/freeze-state-rc2 \
  --label auto-pitch-core --execution-architecture arm64 \
  --artifact /tmp/sattari-release-review-20261126/build/plugins/auto-pitch/AutoPitchCoreContract -- \
  /tmp/sattari-release-review-20261126/build/plugins/auto-pitch/AutoPitchCoreContract

python3 scripts/freeze_tuning_candidate.py stage \
  --state /tmp/sattari-tuning-candidate-20261126/freeze-state-rc2 \
  --build-dir /tmp/sattari-tuning-candidate-20261126/build
```

Record each actual contract command similarly, using a distinct label and
`--artifact` for the tested executable. Include the full POLY contract, new
AutoKey and neural-candidate regressions, callback/resampler contracts, render
smoke, transpose/latency, realtime-allocation, state/bypass and sustained-session
checks. Record invocation architecture; native Apple Silicon execution does not
qualify Intel. The recorded log, source hash and executable hash must remain
unchanged through freezing. A failed recorded check cannot be silently excluded.

Contracts can use freshly built native arm64 executables from the full-suite
review build while the four delivery bundles are universal. Keep these scopes
explicit: universal bundle construction is not a claim that all contracts ran
on Intel. Rebuild affected native targets after the final source changes before
recording their checks. Candidate 20261126.2 additionally builds and records
`HarmonicMaskContract` and `PolyYinDifferenceContract`, then compares the exact
staged POLY AU against the preserved 20261126.1 AU with the same universal probe.
Record the baseline bundle, candidate bundle, probe and qualification script as
artifacts. Keep final CPU acceptance separate from building and other heavy
checks; record both wall-clock and thread-CPU timing, startup, callback budgets,
actual thresholds and tested rates/profiles rather than treating exit code zero
as a general realtime approval.

The exact-AU performance probe sets and verifies `QOS_CLASS_USER_INTERACTIVE`
with relative priority zero on its own render thread, equally for baseline and
candidate, and records the actual policy in each result. It does not alter other
processes. This is an explicit interactive-thread benchmark policy, not a Mach
realtime thread, audio device, or named-DAW acceptance test. Startup and steady
render costs remain separately visible; first-render outliers are retained as
evidence rather than hidden by a warmed-up percentile.

Preserve performance summaries, per-case JSON, timing CSV and input/output hashes
under a nested directory such as `checks/poly-performance-data`, so the freezer
includes and hashes them. Recorder JSON belongs directly in `checks`; auxiliary
JSON belongs below that directory. Raw float renders can remain outside the
candidate when their hashes and the deterministic probe source are retained.
The immutable 20261126.1 archive provides the comparison baseline; its checksum
belongs in the new candidate's validation scope. Do not overwrite the baseline.

Use `--execution-architecture x86_64` with an explicit
`arch -x86_64` command for any Rosetta check, and retain its separate label.

`stage` copies the four AU/VST3 bundles into the preparation directory, embeds
ONNX Runtime, removes absolute runtime search paths, ad-hoc signs those copies
and verifies universal architectures and runtime self-containment. It checks
both native product versions and candidate IDs. Run pluginval or native host
probes on those exact staged bundles and record the bundle as `--artifact`.
Installing an AU for a named-host test is a separate operation with backup and
restoration; this script performs no installation.

Freeze only after the required recorded checks pass:

```sh
python3 scripts/freeze_tuning_candidate.py freeze \
  --state /tmp/sattari-tuning-candidate-20261126/freeze-state-rc2 \
  --output-dir deliverables/tuning-candidates \
  --require-check auto-pitch-core --require-check poly-core \
  --require-check callback-schedule --require-check resampler-phase \
  --require-check autokey-render --require-check neural-candidate \
  --require-check crepe-frame-exchange --require-check no-harm \
  --require-check render-smoke \
  --require-check auto-pitch-vst3-arm64 --require-check poly-vst3-arm64
```

The required labels must match the actual completed records. Add Intel/Rosetta,
soak and native AU checks when those are part of the claimed qualification. The
archive records only executed evidence; it does not create approvals for
listening, DAWs or unsupported configurations. The package includes the four
exact staged bundles, test logs, tested native executables, complete scoped
source/SDK snapshot, notices, source inventory, CMake configuration, per-file
SHA-256 manifest and archive checksum. Test executables preserve their original
bytes and may require the recorded runtime paths; rebuild from the snapshot on
another machine instead of claiming these developer tools are portable installers.

## Open human and distribution gates

Level-matched vocal and real-instrument listening, named-DAW playback/bounce and
save/reopen acceptance, physical-device long sessions, clean install/update,
artifact-specific license checks and final signing/notarization remain separate gates.
The owner's open-source distribution and Mac signing/notarization direction is
already recorded in `LICENSING.md`; it does not need to be requested again. Keep the
candidate internal until the relevant final artifact has completed them.

The wrappers now declare `NEEDS_MIDI_INPUT`, enabling the missing VST3 event-input
bus for MIDI targeting and harmony. An explicit `AU_MAIN_TYPE=kAudioUnitType_Effect`
preserves the existing AU `aufx` type, subtype and manufacturer identity. Generated
metadata and processor fixtures do not replace named-host MIDI routing tests,
particularly for the retained AU effect type. No AU type/session migration is
silently included in this candidate.
