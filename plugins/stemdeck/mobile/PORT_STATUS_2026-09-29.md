# Native mobile port status — 2026-09-29

## Implemented, not a released app

- Independent native iOS/iPadOS 16+ standalone target using the same product source
  list as desktop: JUCE, Tracktion, Rubber Band, decks, capture and arrangement.
- iOS does not search Homebrew for macOS ONNX libraries, launch a separator CLI,
  offer desktop plugin hosting, or embed a hosted browser/audio fallback.
- Deck/stem/pad Files import preserves the iOS picker URL and copies on a worker
  into durable sandbox storage. Actual provider/device behavior remains untested.
- Mobile recording targets a unique Documents/Recordings directory. Background
  recording remains disabled; no interruption or long-session sign-off is claimed.
- Decode checks integer/size/read validity, with a 128 MiB per-source mobile PCM
  preview limit. This is not an aggregate memory/analysis budget.

## Evidence

- Native Xcode project configuration/generation **passed** after correcting a
  missing icon reference. Build tools compiled successfully for the host.
  `build/native-ios-device/configure-after-icon.log` records the passing configure.
  `port-build-missing-icon.log` preserves the earlier failure.
- Three Node platform/source-sharing contracts passed.
- The new pure-C++ decode-budget contract compiled and ran with all 11 assertions.
- Existing desktop granular-render executable passed as a **baseline only**:
  key-lock tempo RMS 0.358925 / 362 positive crossings; resample tempo RMS 0.383093 /
  537 crossings; octave RMS 0.349643 / 709 crossings. It was not rebuilt with this
  port and does not qualify current desktop changes or device audio.
- `git diff --check` passed. No existing desktop app/plugin was replaced.

## Initial blocker (resolved September 30)

The build volume fell to roughly 3.2 GiB free, below the 4 GiB build guard. No full
iOS product compilation, simulator run or physical-device run has completed.
Do not label the generated Xcode project as a working/signed iPhone installer.
Free 10–15 GiB of working headroom or use a writable external build volume, then
run `bash scripts/build-stemdeck-ios.sh device`. Keep the guard; do not lower it
just to pass. The script checks space again after configuration.

After compilation, address any actual compiler portability errors and verify
native output under airplane mode. The current native editor is retained; the
updated React interface/native bridge and project-format migration remain open.
Mobile neural separation, aggregate memory, document workflows beyond these
pickers, touch layout, device routing/recovery and TestFlight distribution also
remain. See README.md for the full boundary.

Other agents' pre-existing edits to shared packaging, Echo and Space were preserved.
This pass is uncommitted and has not been pushed, deployed or submitted to Apple.

## September 30 continuation

- Storage recovered to 18 GiB at start (16 GiB during compilation); the original
  space guard was satisfied without deleting anything.
- Fresh configuration/generation passed. The first build invocation then failed
  because CMake's parallel setting and a second explicit Xcode `-jobs` argument
  conflicted. The script now supplies concurrency through CMake only.
  `build/native-ios-device/port-build-20260930.log` preserves that failure.
- The basic-pitch transcription adapter now explicitly declines desktop command
  discovery/subprocess execution on iOS. Its existing built-in extraction fallback
  remains available. This does not add neural mobile transcription.
- All four Node platform/build contracts passed, and the pure-C++ decode-budget
  contract was freshly compiled and passed. `bash -n` passed for the build script.
- The corrected unsigned device build compiled Rubber Band and began Tracktion's
  graph module. No successful app link or device run has been observed.
  `build/native-ios-device/compile-20260930.log` records this attempt.
- The machine's load average rose as high as 193; the graph compilation made little
  progress. This build attempt was interrupted deliberately, not marked passing.
  Other apps were not closed and other agents' files were not modified.

**Current next step:** pause other heavy work, then rerun
`bash scripts/build-stemdeck-ios.sh device`. Existing objects are retained for an
incremental build. Do not advertise an iPhone/iPad download until compilation,
signing/provisioning and physical-device validation actually complete. Shared UI,
native bridge, mobile neural separation and the other README milestones are still
open. No app was installed, uploaded or submitted during this continuation.
