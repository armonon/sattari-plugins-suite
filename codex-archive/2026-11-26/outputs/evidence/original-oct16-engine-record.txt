# Auto Pitch blocker fixes — 2026-10-16

This follows the [original failure evidence](../autokey-readiness-2026-10-16/README.md).
The original 48 kHz, 120-minute audio soak now passes with **zero missing samples**
(previously 232). Native AU render comparisons pass on arm64 and Rosetta. The actual
Logic bounce retest is blocked by the locked Mac; this document is not release approval.

## Changes

- The vendored BQ resampler now carries fractional input-frame phase across
  changing ratio grids, including returns to unity. Previously repeated rounding
  lost timing fractions. The isolated regression failed all six cases before the
  patch and passes after it. Fixed-ratio filtering retains its previous behavior.
- Auto Pitch gathers input and MIDI into persistent 128-sample processing blocks.
  Main and sidechain audio share that schedule. ARA input is rendered once per
  host callback; each internal block retains its corresponding transport position.
  The added 128-sample delay is included in host latency reporting (3,301 samples,
  68.77 ms at 48 kHz; 3,166 samples, 71.79 ms at 44.1 kHz in Studio).
- Wet and delayed dry audio are queued together. Host bypass fades are applied
  at the current host position, so the processing queue does not postpone the
  bypass transition. Reset clears pending input, output, MIDI and timestamps.

## Completed focused checks

- Resampler phase carry: six mono/stereo, changing-ratio regressions pass.
  Original drift was 1,152–3,456 samples after warm-up; fixed drift is below two.
- Callback schedule: exact output parity at 44.1/48 kHz between 512-sample
  reference callbacks and 64, 127, 1024, and mixed 7/257/31/1024 callbacks.
  Includes MIDI note-on/off at non-aligned sample positions, transport timestamp
  checks, stereo equality, bypassed processing and reset with a partial quantum.
- Final bypass: dry output exactly equals input delayed by reported latency;
  transition curvature stays within the existing gate; no stale replay.
- Realtime safety: zero measured audio-thread allocations after warm-up across
  native/resampled rates, reset and transpose toggles.

## Qualification scope

Completed automated results are recorded below; actual Logic verification is pending. Soaks measure
accelerated **audio duration**, not elapsed DAW playback. The parity fixture uses
the default non-neural monophonic path; it does not qualify asynchronous neural
analysis or all sidechain/full-mix workflows. The original OpenClaw labelled
real-singer dataset is still unavailable, and no new musical-accuracy claim is
being made. The earlier listening clips belong to the earlier staged build;
these DSP changes require fresh listening review. Other products sharing the
vendored resampler need their own release checks before shipment.

## Superseded candidate results

The phase-only candidate reproduced the original first underrun at
4,864.394667 seconds and was stopped after at least 124 missing samples.
The combined phase/scheduler candidate also failed: at least four missing
samples by 70 minutes of audio. Neither result closes the long-session blocker.
The completed 44.1 kHz 20-minute run passed, but does not override those failures.

On the combined candidate, the standalone real-vocal fixture was sample-identical
across 512/1024 callbacks and offline/realtime mode. Logic AU bounces still differed
substantially (about -15 dBFS difference RMS over 82 seconds). Disabling AutoKey did
not eliminate the difference. Dry bypass bounces matched exactly after the opening
fade. A new stopped-input/restart regression failed at both rates, active and bypassed.
Transport-reset handling and R3 frame-accounting changes are under investigation;
all earlier candidate bundle validation results must be distinguished from later builds.

## Current engine candidate: completed checks

All 12 no-harm checks pass across the final runs, including the full 120-minute
48 kHz soak. See `regressions-engine-final.log`, `safety-engine-final.log`, and
`soak-engine-final-48k-120min.log`. Check 11 excludes the known transpose timing
defect from its acceptance gate; this remains an open release issue.

The later engine candidate adds explicit playback-start/seek resets, clears the
bypass delay and MIDI targets, resets the stretcher pitch before restarting,
corrects BQ reset history/phase handling, and advances R3 timing per emitted frame.

- 24 callback partition/restart/relocate comparisons pass exactly at 44.1/48 kHz,
  active and bypassed. Relocation does not rely on the host calling `reset()`.
- 13 vendor checks pass: six phase-carry cases, four reset-versus-fresh cases,
  and three R3 callback partitions. The R3 partition test fails with the original
  frame-accounting code, including different emitted sample counts.
- No-harm checks 6, 10, and 12 pass: bypass, buffer-independent latency (including
  reset), and zero measured audio-thread allocations after warm-up.
- Real-vocal render parity: all six comparisons are sample-identical.
- AutoKey acquisition: 36/36; invalid CLI rejection: 15/15. These are synthetic
  acquisition tests, not held-out real-singer accuracy.
- Native and Rosetta AU validation pass; strictness-10 VST3 pluginval passes on
  both architectures with GUI tests enabled.
- 44.1 kHz 20-minute audio soak passes: no underruns/fail-safe primes, stable
  latency and memory, finite output.
- 48 kHz 120-minute audio soak passes in 1,513 seconds: zero underrun samples and
  zero fail-safe primes; latency stays 3,301 samples; output stays finite; RSS
  30.3 -> 29.8 MB. Mean callback time falls from 2,946.8 to 1,836.5 microseconds.
  All 24 synthetic key sections match (reported behavior, not singer accuracy).

The current AU has not yet completed Logic bounce verification: the Mac locked
before the new DAW run. Earlier failed Logic renders belong to the superseded
candidate. The original installed AU has now been restored and all original file hashes verified.
Logic device/buffer settings still need UI restoration after unlock (test settings:
BlackHole 2ch output, input None, buffer 512; prior settings: MacBook Air Speakers,
input None, buffer 64).

Fresh three-clip comparisons are under
`build/autopitch-blockers-20261016/listening-engine-candidate/listening/`.
They compare the previous AutoKey-fixed build with the engine candidate, preserve
frame counts and match RMS within 0.01 dB without clipping. Used-key traces are
unchanged for all three clips; audible differences therefore must not be described
as an AutoKey accuracy improvement. The original listening page remains untouched.

## Installed AU interface test

`plugins/auto-pitch/tools/auto_pitch_au_host_probe.mm` loads the installed AU through
AudioComponent/AudioUnit APIs and supplies native input, tempo, transport and
render callbacks. It does not open an audio device. The private 12-second vocal
fixture is rendered as 48 kHz stereo (identical input channels), with AutoKey off
and on. All ten comparisons pass per architecture on arm64 and x86_64/Rosetta:
512/1024 callbacks, offline/realtime flags, and restart after 48,017 stopped-input
samples without an explicit host reset. Outputs are finite, non-silent, stereo
identical, and sample-identical between each pair. These are native AU host API
checks, not Logic or wall-clock device playback qualification. See the two
`au-host-*-final.log` files and the tool's build/run instructions.

The AutoKey core evidence/isolation checks and ARA selected-clip SDK contract also
pass. The latter does not qualify actual ARA binding inside Logic.

## Remaining release limits

- Logic offline/realtime bounce parity is pending on an unlocked Mac. Native AU
  API parity does not close that host-specific check.
- The persistent scheduler adds 128 samples to every engine's reported latency
  (2.67 ms at 48 kHz, 2.90 ms at 44.1 kHz). The fixtures above exercise Studio;
  Live/Extreme monitoring latency and associated product claims need separate review.
- Transpose-to-Key still has the previously reported ratio-dependent timing offset:
  approximately +26 ms at 44.1 kHz/-12 semitones and +19/-17 ms at 48 kHz for
  -12/+12 semitones. Check 11 gates FIFO health, not those delay offsets.
- No wall-clock two-hour DAW/device playback, actual Logic ARA binding, Windows
  qualification, signing/notarization, or restored OpenClaw held-out singer
  benchmark is claimed by this report. These results are not release approval.
