# Reproductions required before release

## Long-session Studio FIFO underrun

Run from the repository root after building `AutoPitchNoHarm`:

```sh
build/local/plugins/auto-pitch/AutoPitchNoHarm --check 8 --long-minutes 120
```

Default settings are 48 kHz and 512 samples, with AutoKey enabled and synthetic
vocal material modulating every five minutes. `transpose` in the diagnostic
log refers to the **input generator's pitch offset**, not the plugin's
Transpose-to-Key control. The first diagnostic failure was at 4864.394667 audio
seconds (81.07 minutes), section 16, input offset +4 semitones. Earlier sections
with the same offset did not underrun. This establishes a long-session failure,
not its cause. Do not shorten the fixture to that phrase and assume it preserves
the reproduction: accumulated engine state may matter.

The underrun counter counts missing output samples per timeline, not events or
channels. The processor zero-pads missing output and consumes only available
FIFO samples. A correction must address both audio continuity and subsequent
alignment with the reported latency. Simply adding headroom or resetting the
engine is not qualified by the existing short checks.

Acceptance: zero underruns and fail-safe primes in repeated full-length runs;
finite output; stable reported and measured latency; passing 44.1 kHz resampled
path, automation, bypass, and transpose checks. Re-render the listening clips
and perform actual elapsed-time DAW playback after a DSP change.

## Callback-size-dependent correction

```sh
python3 scripts/qualify_autopitch_render_parity.py --help
```

Use the existing private `daw-evidence/parity-input.wav`, the rebuilt
`AutoPitchBench` executable, and a new empty output directory. The gate renders
AutoKey off/on, 512/1024-sample callbacks, and realtime/offline processing flags.
Same-size mode comparisons passed; different callback sizes failed with AutoKey
both off and on. See `render-parity-gate.json`. The native Logic offline/realtime
bounces also differed substantially; this fixture does not prove callback size
is their only cause.

The Rubber Band ratio subdivision occurs downstream of callback-wide pitch
analysis. Its 128-sample grid alone does not establish host-independent pitch
decisions. A fix must preserve MIDI sample offsets, timeline/ARA processing,
state transitions, and latency reporting. Require the render parity gate and
repeat the native Logic bounce comparison before accepting it.

## Other outstanding qualification

- Transpose-to-Key output timing exceeds reported latency in some octave-shift
  cases; the FIFO-only pass intentionally does not gate this measurement.
- Actual ARA binding needs a compatible host; the installed arm64-only Logic
  executable cannot run Apple's required Rosetta configuration.
- Original OpenClaw labelled real-singer datasets remain unavailable here.
  Synthetic acquisition passes and unlabelled listening clips cannot replace
  that accuracy benchmark.
- Accelerated audio-duration soaks are not two hours of elapsed DAW playback,
  and the focused Logic smoke is not the full host/platform release matrix.
