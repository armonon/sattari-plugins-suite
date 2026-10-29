# Native StemDeck iPhone/iPad port

This is the real C++/JUCE/Tracktion product, **not** the hosted-web Swift wrapper
in `sattari-custom-site/site/packaging/apple`. The desktop installer is untouched.
Both native targets read `../StemDeckSources.cmake`; do not fork an imitation
audio engine or replace missing native behavior with silent browser fallbacks.

## Build

From `/Users/lillypad/Projects/StemDeck`:

```sh
bash scripts/build-stemdeck-ios.sh device
bash scripts/build-stemdeck-ios.sh simulator
node --test scripts/test-stemdeck-mobile-contract.mjs
```

Xcode 26.2 is the toolchain used for initial port work. The isolated output is
`build/native-ios-device` or `build/native-ios-simulator`. iOS/iPadOS 16+ and both
device families are configured. The script requires 4 GiB free, builds at low
parallelism, and does not install apps/plugins, sign or submit anything to Apple.
It never deletes files to create space. The generated Xcode project can later
be opened to select the owner's signing team and a physical device.
Set `STEMDECK_IOS_BUILD_DIR=/absolute/external-drive/build-folder` to build on a
different volume; use separate folders for device and simulator builds.

## Engine boundary

- Native sources cover decks, sync/time-pitch, imported stems, pads, MIDI,
  input processing, recording, capture events and arrangement machinery.
- No browser view or website URL is compiled into this target. The first port
  retains the existing native editor; **it does not yet have the latest React UI**.
- Desktop AU/VST hosting is disabled. AUv3 hosting is a separate mobile integration.
- Never link a Homebrew/macOS ONNX library into iOS. The first target explicitly
  disables ONNX. Neural separation is not available. Existing heuristic DSP is
  not Neural Mix-quality separation; imported stems are the reference path.
- Background audio is intentionally not declared qualified. Audio interruptions,
  route changes, foreground suspension and recording recovery require device tests.

## First portability repairs

The deck, stem and pad pickers retain the actual iOS URL/security bookmark while
streaming a copy on a worker into Documents/Imported Audio. Native deck readers
then get a durable sandbox path. Originals are untouched and filenames cannot
escape the unique import directory. This first importer caps encoded input at
512 MiB and requires 1 GiB free. It is not a library/cloud synchronization service.

Recordings use unique Documents/Recordings directories instead of trying to stream
to a transient document-picker save URL. Files sharing is enabled. The initial
free-space guard is not a long-session reservation or a recovery qualification.

Decode rejects invalid/overflowing frame counts and failed reads. On mobile it
also rejects sources exceeding 128 MiB of decoded PCM before allocation. This is
a **per-source preview limit**, not a total session memory bound. The existing
engine's whole-source decode and analysis need windowing/budget work for large
mobile sessions. A five-minute stereo 48 kHz float decode is about 110 MiB.

## Next milestones — do not label this a release

1. Complete unsigned iOS compilation and native engine render tests; preserve
   compiler failures and fix portability errors without changing desktop behavior.
2. Physical iPhone/iPad: Files import, playback/seek, input permission and capture,
   route changes, interruptions, save/reopen and export with airplane mode enabled.
3. Bound aggregate decoder/analysis memory, test long recordings and recover after
   interruptions. Complete document workflow auditing beyond deck/stem/pad imports.
4. Build the React Studio interface as local resources, define a versioned native
   engine bridge and map its transport, source, capture, arrangement and mixer
   semantics. Do not simply bundle the website while still routing audio to Tone.
   Mac and iOS should share that UI/bridge, while the browser keeps its web backend.
5. Migrate project formats/assets deliberately: native SessionModel files and web
   SATPROJ6 archives are not automatically interchangeable today.
6. Integrate an iOS-capable separation runtime and model with a measured memory/
   latency budget. Qualify AUv3 separately from desktop plugin hosting.
7. Touch/accessibility QA, redistribution-license review, provisioning, signing,
   TestFlight and App Store review. A successful compile is not device or release
   qualification. Do not upload an unsigned `.app` as an iPhone download.

The previous online wrappers remain development prototypes, not the target product.
