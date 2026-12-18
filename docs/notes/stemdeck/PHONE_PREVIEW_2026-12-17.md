# Phone version on the Mac, 2026-12-17

The phone app (`plugins/stemdeck/mobile`) now builds and runs on macOS as a preview:
the same screens and engine, compiled with `SATTARI_STEMDECK_NATIVE_MOBILE=1`.

    cmake -S plugins/stemdeck/mobile -B build/mobile-preview -G Ninja -DCMAKE_BUILD_TYPE=Release -DSTEMDECK_MOBILE_DESKTOP_PREVIEW=ON

Tests are built by name. `StemDeckMobileRender <dir> <w> <h>` draws every screen; set
`STEMDECK_PREVIEW_SAFE_TOP` / `_BOTTOM` for the notch (59/34 for 390x844 and 430x932,
20/0 for 320x568 and 375x667).

## The flow test

`StemDeckMobileFlow [songA songB [seconds]]` presses the real buttons with the audio
running on its own thread at real-time pace: load two songs, play, line up, record, cut
and bring back a vocal, crossfade, stop, split a part, change its level, play the edit,
pick -14 LUFS on the master page, export, read the file back and measure it.
Separation models were switched off, so this is the quick split and the DSP beat grid.
The phone build has no ONNX, so the DSP grid is what a phone uses too.

| | Generated, 124 + 128 BPM | FMAK 121208 + 121213 | FMAK 112315 + 112369 |
|---|---|---|---|
| Checks | 48 of 48 | 44 of 46 | 44 of 46 |
| Beats line up on screen | yes, beats and bars | **no, 151 ms then 225 ms off** | **no, 110 ms then 21 ms off** |
| Hits in the two recordings | 1 ms apart | not a reliable reading | not a reliable reading |
| Audio or moves dropped | 0 | 0 | 0 |
| Export asked for -14 LUFS | -14.01 | -14.01 | -14.01 |
| True peak, ceiling -1 | -1.03 dBTP | -1.03 dBTP | -1.03 dBTP |

**Open: lining up real songs.** This branch has the older `matchDecksToLeader`. The timing
work in the main checkout replaces it with one shared count, `getDeckBarGrid` (`BarGrid.h`).
After the merge: fill `barGridFor` in `MobileBarGrid.h` from it and delete the rest of that
file. It is the only place the phone counts bars (board, beat message, wave page). Until then
it numbers the marked beats one by one, so bars are off after a half-time stretch, where the
grid has a line only every second beat. Then run the flow on the two FMAK pairs again. Do not call phone sync
good on real songs before that.

## What was wrong and is fixed

- The export's LUFS and true peak report was overwritten at once by "Export saved".
- After a correct line-up the screen said "Bars are 1 beat apart": `getDeckBeatGridLines`
  counts bars from the first beat when no downbeat is set by hand, the line-up from the
  detected one. The phone now counts like the line-up.
- Stem switches were off until separated stems existed. The quick split answers them now,
  as on the desktop. They stay off only where separated stems are still missing.
- A tap on a stem while another is alone did nothing you could hear. Now as on the desktop.
- The master page has the export loudness choice and the LUFS, range and true-peak readings.
- Blocks look everywhere: white ground, stem blocks, black bar. No "deck" on screen. Nothing
  cut off and no target under 44 points at 320x568, 375x667, 390x844, 430x932
  (`StemDeckMobileLayout` fails on either).
- `StemDeckMobileArrangementContract` expected the fader scale from before 2026-12-11.

## iOS Simulator

`mobile/build-simulator.sh` builds without xcodebuild, which refuses to run without the
iOS 26.2 platform. It needs only the SDK inside Xcode. `NativeStems.cmake` picked the device
SDK for simulator builds under Ninja (a lower-case "simulator" test against
`iPhoneSimulator26.2.sdk`); fixed.

**It runs there (2026-12-17).** Built for the simulator, installed with `simctl` on a
throwaway iPhone 17 device (iOS 26.4 runtime, kept in `build/sim-devices` and deleted after),
it launched, drew the empty Perform screen in the Blocks look inside the real notch and home
bar, and was still running after a minute. Unsigned apart from the linker's ad-hoc seal.
Nothing was tapped: the Claude simulator panel needs Xcode to be the selected developer folder
(`sudo xcode-select -s /Applications/Xcode.app/Contents/Developer`, the owner's call), and
`simctl` cannot tap. Core ML said "MpsGraph backend validation on incompatible OS": the
simulator has no Neural Engine or Metal graph backend for the model, so stem speed and
quality on a phone are not known from this.

## Needs a real iPhone

Microphone and its permission, the audio session and route changes, calls and other
interruptions, background audio, finger touch, the real notch, the share sheet and Files,
speed, heat and memory with Core ML stems, and listening.

## Shared code this leans on

`MobileChannelCard.h` uses `StemBlock`, `LevelBar`, `PositionStrip`, `ReadoutButton`,
`showReadouts`, `ChannelView` and `Crossfade` from `BlocksPerformView.h`/`BlocksModel.h`.
`WaveformDisplay.cpp` draws in ink on the phone and leaves out the ghost play sign.
`MobileExport.cpp` is unchanged and needs no change for this.
