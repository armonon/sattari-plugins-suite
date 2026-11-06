STEMDECK — PROGRESSIVE DJ STEMS
Updated November 5, 2026 (America/Los_Angeles)

CURRENT BEHAVIOR

This native app now prepares and plays four stems progressively. It no longer
waits for complete-track separation before enabling playback. The scope is DJ
tracks already available as files. This folder contains the feasibility app and
validation harnesses. The shared engine, pinned model and notices now belong to
plugins/stemdeck/native. The main JUCE StemProvider is wired to that engine through
AppleStemEngine and a Swift C ABI; its current setup and test gate are documented
in plugins/stemdeck/native/README.md. Historical measurements below belong to this
feasibility app, not automatically to the new main-app integration.

1. Launch the app. It loads and warms one reusable Core ML model in the background.
2. Drop or import a track. Preparation starts automatically. An early import
   includes any remaining model warmup in the displayed readiness measurement.
3. Drums, bass, music and vocals become playable together after the first region.
   Press Play; later regions continue preparing ahead of the playhead.
4. Mix, mute, pause or seek within the prepared range. Once preparation finishes,
   the whole track is seekable and complete stem WAVs are available for export.

If playback reaches unavailable audio, all four lanes stop at the same boundary
and visibly buffer until the next region arrives. There is no hidden original-
track fallback and no vocals-first approximation. This is DJ-file separation;
real microphone separation is outside the current scope.

LOCAL APP

  build/StemDeck Stem Lab.app

The local macOS build includes the model and license notices. It supports native
file-picker import and file-URL drag/drop. Existing exports can be reopened with:

  open "tools/scnet_native/build/StemDeck Stem Lab.app" --args \
    --stems "/absolute/path/to/a-completed-output-folder"

Run that command from the repository root. Reopening exports does not measure
fresh separation. The first-ready performance tests below performed real model
inference into new directories and did not reuse cached stems. Generated test
audio was removed after verification to recover disk space; evidence is retained.

HISTORICAL MEASURED FEASIBILITY PIPELINE — M3 MAC, 24 GiB RAM

Real 96-second music from the existing Tracktion DemoRunner edm_song.ogg:
  First four committed, immediately readable stem files: 1.280 seconds after
    model construction, or 2.195 seconds including model construction.
  First available music: 3.9 seconds, all four stems together.
  Only 344,064 source frames (~7.802 seconds) were decoded at first publication;
    the remaining ~88 seconds of the song had not been decoded yet.
  24 progressively published regions cover all 4,233,600 frames exactly.
  Complete audio processing/export: 25.428 seconds. Playback need not wait for it.
  Sampled child RSS peak: 581.6 MiB, including the validation harness; excludes
    separate GPU/Core ML services. Model/OS caches uncontrolled.

Validation opened/read all four chunk WAVs inside each callback, before allowing
inference to continue. All 33,868,800 region PCM samples matched the final exports
bit for bit. All four final WAV hashes also match the earlier offline reference:
the progressive change preserves the actual separation result.

Producer-only deadline calculation (80 ms hypothetical playback lead) found zero
missed deadlines and at least 2.922 seconds of headroom for every subsequent
region. This is explicitly distinct from actual audio-device playback evidence.
App-level import-to-playable and render-clock observations are recorded separately
in app-readiness.json when an app job completes; they include UI delivery and PCM
loading. First ready is not the same as first speaker output or acoustic latency.

Actual app imports with an already warmed model made all four buffers playable
in 1.333 seconds and 2.072 seconds. In the second run, the user-operated Play
control started actual rendering while separation was only 8.125% complete.
At full-preparation completion (69.904 seconds after import), playback had
advanced 64.490 seconds with zero underruns and three resident regions. The
first render observation at 5.412 seconds includes time before pressing Play;
it is not an automatic-start latency measurement. The first GUI run took
31.039 seconds to finish all exports. Both timings are retained rather than
substituting the faster command-line completion time for the app result.
See progressive-gui-{first,playing}-{readiness,pipeline}.json in evidence/.

Actual muted AVAudioEngine transport checks passed with synthetic audio:
  - All four rendered sample clocks align within 1.0 frame after host normalization.
  - Deliberately withholding a region stops all four nodes at the prepared edge;
    delivery resumes without a timeline rewind.
  - Pause, prepared-range seek and completed-track EOF work.
  - Reset invalidates in-flight background reads and stale completion callbacks.
  - Twelve queued regions render through a three-region PCM cache with zero
    unintended underruns. Cache memory and open file handles remain bounded.
These transport tests are not perceptual separation-quality tests.

Evidence: evidence/progressive-edm-{pipeline,validation,process}.json.
Older edm-96s/vocal-short evidence records the prior offline prototype and is
retained as a historical reference, not a claim about progressive readiness.

BUILD / REPRODUCE

Apple Silicon macOS 14+, full Xcode; Python 3.9+ only for optional model download.
No Python ML/audio runtime, remote inference, subscription or service is used.

  python3 plugins/stemdeck/native/fetch_model.py
  zsh tools/scnet_native/run_checks.sh
  zsh tools/scnet_native/run_playback_checks.sh
  zsh tools/scnet_native/build_cli.sh
  tools/scnet_native/build/stemlab \
    plugins/stemdeck/native/Models/scnet_coreml.mlpackage \
    /absolute/path/to/song.wav /absolute/path/to/NEW-output-folder

CLI emits four_stems_playable events while inference continues. --warm-model
optionally performs an explicitly measured warmup before the track job. For the
real-region parity/deadline harness (performs one inference run):

  zsh tools/scnet_native/run_progressive_checks.sh \
    /absolute/path/to/scnet_coreml.mlmodelc \
    /absolute/path/to/song.wav /absolute/path/to/NEW-check-folder

Compile and bundle the portable model for macOS:

  DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer \
    xcrun coremlcompiler compile plugins/stemdeck/native/Models/scnet_coreml.mlpackage \
    tools/scnet_native/build --platform macOS --deployment-target 14.0
  bash tools/scnet_native/build_app.sh \
    --model tools/scnet_native/build/scnet_coreml.mlmodelc

The Core ML package must be compiled for each destination platform. Generate the
iPhone project with xcodegen, choose an available phone and signing team in Xcode:

  xcodegen generate --spec tools/scnet_native/App/project.yml

The paired iPhone was unavailable during those historical measurements. It is
available in the current integration session; installation and physical timing
remain pending qualification. A successful unsigned iOS build is compilation
evidence only; no two-second phone performance guarantee follows from Mac results.

IMPLEMENTATION AND LIMITS

StemWindowSource decodes/resamples only the needed prefix into a rolling buffer,
while writing input.wav and a temporary raw seek spool. Backward reads use that
spool even before the WAV closes. It supports mono/stereo, resamples to stereo 44.1 kHz,
and validates finite samples and exact EOF. Model analysis uses 7.8-second windows
with a 3.9-second hop. The first 3.9 seconds is final after the first window.
All four normalized overlap-add prefixes are saved and closed before one atomic
region callback. App playback reads four complete PCM buffers off the UI thread
and schedules all four against the same sample clock. Only three regions reside
in the playback PCM cache; older/prepared regions remain file-backed.

Complete input/stems, progressive chunk copies and the seek spool require about 3.53 MB per
second of source audio. Disk space is checked before work; maximum track length
is 30 minutes. Existing output directories are never overwritten. Cancellation
before publication removes the new directory; after publication it retains the
chunks with INCOMPLETE.txt so a player never loses files during shutdown. The app
stops playback before cancelling. Incomplete folders can be removed after closing
the job. No inference, decode, file I/O or FFT work runs in an audio callback.

Raw exports retain float levels, including peaks above 0 dBFS. The audition bus
has headroom and an Apple peak limiter; no independent stem normalization changes
the model balance. Music is the model's other source.

MODEL CONTRACT / RIGHTS

SCNet native Core ML conversion, demixr/scnet-executorch v0.1.2.
Portable archive SHA256:
  d15357c0abc901defb76282178966b0c41cc3e7b9ad34a8a0fd4598b11043c2f
Mac compiled archive used for tests SHA256:
  be643849c2a1402f7924d820ed305f01845b3f3aa03a17436591cec65c8fb94d
Exporter pin: 89f043bb939eb8726e9875d05e480b2a007fabc0
Original SCNet pin: 5d95bf96b19c3eede63248d171efeca8e3abb948

343,980 stereo samples, right-zero-pad 1,108; 4096-point rectangular orthonormal
STFT, hop 1024, centered reflect padding. Spectrum input [1,4,2049,338] in
Lreal/Limag/Rreal/Rimag order. Global mean/sample-std normalization divides by
std+1e-5, reconstruction multiplies by std only. Respect padded Core ML output
strides. Output drums/bass/other/vocals. Positive triangular normalized 50%
overlap between model windows; no residual redistribution. CPU+GPU requested;
no claim of ANE execution. Host DFT, transform, resampling and streaming-prefix
checks are in run_checks.sh and do not require inference. The current host gate
also passes exact forward/backward random-read parity against continuous decode
at 44.1/48 kHz, bounded source-prefix availability, seek-spool cleanup, tiny input
and exact-window EOF cases. These are generated-signal correctness checks.

Original SCNet and Demixr conversion MIT notices are in
plugins/stemdeck/native/Licenses/ and in app
bundles. Original author's weights clarification:
https://github.com/starrytong/SCNet/issues/35#issuecomment-4999873539
Pinned host contract:
https://github.com/demixr/scnet-executorch/blob/89f043bb939eb8726e9875d05e480b2a007fabc0/export_scnet_core.py
No model weights, source music or generated music outputs are committed to git.
Temporary downloaded audit-model copies were also removed after measurement to
recover disk space. The portable model in plugins/stemdeck/native/Models/ and
bundled app model remain. tools/scnet_native/fetch_model.py is a compatibility
entrypoint for the production model fetcher; no duplicate engine source is kept.

Still needed for production: physical-iPhone latency/thermal/battery testing,
representative music listening/quality evaluation and long-session qualification.
The main provider now implements cooperative multiple-track scheduling, priority
seeks and content-validated persistent caches. Its real-model integration gate
must be run separately; the historical app numbers above do not certify it.
