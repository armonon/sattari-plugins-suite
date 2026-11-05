STEMDECK STEM LAB — NATIVE FOUR-STEM PROTOTYPE
Built and tested 2026-11-05

This is a working, separate feasibility app in the canonical StemDeck-iPhone
repository. It is not wired into the shipping JUCE deck, website or live microphone
engine. It imports local audio, runs the real SCNet model through native Core ML,
writes drums/bass/music/vocals, and auditions the four files on one audio clock.
No fake stems, server service, runtime Python, or subscription API is involved.

TRY THE LOCAL BUILD

The prepared macOS app is in build/StemDeck Stem Lab.app. It includes the model.
It can import a mono or stereo audio file, prepare four stems, and play/mute/mix/
seek them. A peak limiter protects audition output; raw WAV files remain float32
and retain the model's levels. Export folders appear in Documents/StemDeck Stem Lab.

Launch the tested music with:

  open "tools/scnet_native/build/StemDeck Stem Lab.app" --args \
    --stems "$(pwd)/tools/scnet_native/build/EDM-Test"

Run that command from the repository root. Existing prepared outputs are reused
without inference. build/ and Models/ are intentionally ignored by git.

REBUILD / COMMAND LINE

Requires Apple Silicon macOS 14+, full Xcode, Python 3.9+ for the optional download
helper (no Python audio/ML dependencies), and xcodegen for the iPhone project.

  python3 tools/scnet_native/fetch_model.py
  zsh tools/scnet_native/run_checks.sh
  zsh tools/scnet_native/build_cli.sh
  tools/scnet_native/build/stemlab \
    tools/scnet_native/Models/scnet_coreml.mlpackage \
    /absolute/path/to/song.wav /absolute/path/to/NEW-output-folder

The CLI accepts a portable .mlpackage or the matching platform's .mlmodelc.
The output directory must not already exist; failures/cancellation remove only
the new job directory. Each successful job contains input.wav, drums.wav,
bass.wav, music.wav, vocals.wav and a timing/validation report.json.
The prototype accepts mono/stereo files up to 30 minutes and checks free space.
Decode resamples to stereo 44.1 kHz. Memory use is bounded by a model window,
not the full song. Disk use is approximately 1.76 MB per second for all five WAVs.

For a self-contained Mac app, compile the downloaded package for macOS first,
then pass the resulting .mlmodelc folder to build_app.sh --model PATH. For example:

  DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer \
    xcrun coremlcompiler compile tools/scnet_native/Models/scnet_coreml.mlpackage \
    tools/scnet_native/build
  bash tools/scnet_native/build_app.sh \
    --model tools/scnet_native/build/scnet_coreml.mlmodelc

IPHONE

The same Swift DSP, audio I/O, separator and player are in App/project.yml.
The uncompiled portable package belongs in Models/ before generating the project.
Xcode must compile it for iOS; a macOS compiled model is not an iPhone model.

  xcodegen generate --spec tools/scnet_native/App/project.yml

Open the generated Xcode project, choose a signing team and an available iPhone,
then run. The app uses Files import and keeps exports in its Documents directory.
An unsigned device-target build verifies compilation, not device execution.
The final unsigned iOS17 Release device-target build passed with its iOS-compiled
model and both MIT notices. Local product (temporary build location):
  /tmp/stemdeck-stemlab-ios-build/Build/Products/Release-iphoneos/StemDeckStemLab.app

MEASURED EVIDENCE (M3 MAC, 24 GiB RAM)

96.000 s real music from the existing Tracktion DemoRunner edm_song.ogg:
  Decode + transforms + inference + overlap + WAV output: 23.638 s.
  Model construction/load: 0.777 s separately.
  Four files: exactly 4,233,600 stereo frames each, 44.1 kHz, float32.
  First internally finalized 3.9 s of all four stems: 1.577 s after work began.
  This milestone does NOT yet enable progressive playback in the app.
  All complete files are exposed together after processing finishes.
  Sampled child RSS peak: 418.2 MiB; excludes separate GPU/Core ML services.

1.360 s real JUCE singing recording:
  File pipeline: 1.801 s; model load: 0.251 s separately.
  Vocal RMS 0.1912; other individual stem RMS values below 0.01.
  This is a routing sanity check, not a quantitative quality benchmark.

Both runs passed independent ffprobe validation of codec/rate/channels/exact
frame count; all four stem files have distinct hashes. Finite samples, lengths,
peaks and RMS are checked by the native pipeline. Evidence JSON is in evidence/.
The measurement runner limits time/RSS/disk and records the actual test scope.
The model and OS caches were uncontrolled; do not label this a cold-start result.
The vocal stem can exceed 0 dBFS (measured peak 1.256). Float WAV retains it;
the player limiter handles audition. No independent per-stem normalization.

The actual GUI path also passed: Import audio, choose singing.ogg in the native
picker, Prepare four stems, observe progress and Ready with all four outputs.
That separate app run measured 4.570 s processing + 0.972 s model load; timings
vary with resource contention/caches. It is recorded separately, not replaced
with the faster CLI number. A shared SwiftUI importer fixed a real picker bug
found by this check. Muted playback testing verified clock advance, pause, seek,
faders and mutes. The peak-limiter graph instantiated and rendered successfully.

Meaningful host checks in run_checks.sh:
  - Independent Double DFT versus Accelerate (max error 1.19e-7).
  - Float32 transform identity (max error 7.45e-8).
  - Exact spectral normalization contract, including epsilon asymmetry.
  - Float16 reconstruction difference (max 5.47e-5); silence exactly zero.
  - 48 kHz mono to 44.1 kHz stereo: exact frame count and mono duplication.
  - 44.1 kHz stereo channel/sample preservation and partial-window padding.
  - Cooperative audio-decode cancellation.

MODEL / TRANSFORM CONTRACT

Native mixed-precision Core ML SCNet from demixr/scnet-executorch v0.1.2.
Portable archive SHA256:
  d15357c0abc901defb76282178966b0c41cc3e7b9ad34a8a0fd4598b11043c2f
Mac compiled archive used for measured runs SHA256:
  be643849c2a1402f7924d820ed305f01845b3f3aa03a17436591cec65c8fb94d
Exporter pin: 89f043bb939eb8726e9875d05e480b2a007fabc0
Original SCNet pin: 5d95bf96b19c3eede63248d171efeca8e3abb948

343,980 input samples per stereo channel (7.8 seconds); right zero padding 1,108.
4096-point rectangular orthonormal STFT, hop 1024, centered reflect padding.
Input [1,4,2049,338]: L real, L imaginary, R real, R imaginary.
One global spectrum mean and sample standard deviation; divide by std+1e-5.
Output [1,4,4,2049,338]; honor actual Core ML strides (rows are padded).
Denormalize with std, not std+epsilon; inverse transform and exact crop.
Output order drums, bass, other, vocals; UI/file name music means model other.
The file host adds positive triangular, normalized 50% overlap between windows.
No residual redistribution or extra waveform/per-stem normalization is applied.
CPU+GPU is requested; this does not claim ANE execution.

Original SCNet and the Demixr conversion are MIT licensed; full notices are in
Licenses/ and bundled in the audition app. Original author's explicit weights
clarification: https://github.com/starrytong/SCNet/issues/35#issuecomment-4999873539
Exporter reference:
https://github.com/demixr/scnet-executorch/blob/89f043bb939eb8726e9875d05e480b2a007fabc0/export_scnet_core.py
No third-party test recordings or generated music outputs are committed.

WHAT IS STILL UNPROVEN / NEXT ENGINE WORK

This demonstrates actual native file separation and synchronized audition.
It does not establish instant four stems on iPhone, a shipping-quality engine,
model quality on a representative music corpus, sustained thermal performance,
four-deck load, or low-latency microphone separation. The paired iPhone was not
available for physical execution during this work.

Faster-than-duration file processing is not zero latency: this noncausal model
reads a 7.8-second context, including future samples, from a loaded file. A live
microphone cannot provide future audio. Preserve direct monitoring for vocals;
do not put this separator in the microphone monitoring/render callback.

The remaining production work is a prioritized region cache and progressive
four-stem scheduling, seek/underrun behavior, native bridge to StemProvider,
device measurements and real-music listening/quality gates. All decoding, model
loading/inference, FFT work and disk I/O currently run off the audition audio
callback and UI thread. Cancellation is checked around synchronous Core ML
calls; an in-progress prediction must return before it can stop.
