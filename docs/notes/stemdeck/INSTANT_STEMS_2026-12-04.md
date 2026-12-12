# Instant stem knobs (2026-12-04)

Goal (djay-style): the stem knobs work the moment a track loads. No
separate-then-reload step, and no clicks when you turn them.

## What was already there

- Per-channel stem gain knobs, one under each waveform column.
- The live separator (`RealTimeStemSeparator`). It drives the knobs while no
  separated stems exist.
- Automatic background separation on load, which swaps in neural stems when
  they finish.
- Captured stem mute and solo events (`setStemMutedDispatched`).

## What changed

1. **The bass kill now actually kills (live separator v3).** The old split was
   `bass = LP4(mid)` and `upper = input − bass`. The four stems summed back to
   the input exactly, but LP4 rotates phase across its own passband. That left
   most of the bass inside the upper stems.
   - Before: killing BASS on a 55 Hz line removed **1.3 dB**.
   - After: a phase-matched Linkwitz-Riley crossover (LP4/HP4, per channel, with
     stereo bass) removes **41.5 dB**. The top line stays within 0.03 dB.
   - The vocal signal is now carved complementarily from the upper mid, so it
     also cancels in phase when subtracted.
   - Trade-off: the stems now sum to an allpass of the input, not the input
     itself. `TrackDeckBody` bypasses the separator at unity and crossfades
     dry ↔ split over 20 ms, so that difference is never switched in hard.
2. **Gains glide instead of stepping.** A 30 ms linear glide, timed in samples
   rather than blocks so it is the same at any buffer size. It runs per sample
   in `DeckPlayer` (prepared stems, every playback path) and as a per-block ramp
   in `TrackDeckBody` (live split, prepared-stem FX path). Kills and knob turns
   no longer click or zipper.
3. **Tap a stem name to kill it.** The VOX/DRM/BAS/OTH column headers are now
   tap targets (Option-click or right-click solos). They drive the existing
   captured mute/solo events, so a kill is recorded intent and replays.
4. **Stem source chip** on each channel's waveform strip:
   - `LIVE`: the live crossover split.
   - `AI n%`: neural stems arriving.
   - `AI`: neural stems ready.
5. **Desktop Core ML build.** `-DSTEMDECK_NATIVE_COREML=ON` (macOS 14 floor,
   single arch). It needs full Xcode for `coremlcompiler`; prefix the build with
   `DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer` when
   `xcode-select` points at the Command Line Tools.

## Evidence

`StemDeckStemKnobs` (new, contract label) checks:

- Instant kill with no separated stems.
- Click-free glide on the live split at 128 and 512 block sizes.
- Click-free glide on prepared stems.
- Inaudible engage.
- Exact dry return.

It failed on the old separator (−1.3 dB) and passes on v3.

**Synthetic signals only.** Sines stand in for a bass line and a top line. This
proves the control path, its timing and the crossover maths. It does not prove
separation quality on music, which has not been listened to or graded.

## Still open

- The handoff from live split to neural stems is still a hard switch when stems
  publish. It is audible if knobs are far from unity at that moment.
- Real-music listening for v3 (snare/vocal bleed, dense mixes).
