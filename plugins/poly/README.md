# POLY

POLY is the polyphonic tuning variant in the Sattari Auto Pitch suite. It has
its own AU/VST3 identity while compiling the production Auto Pitch processor,
Auto Key detector, editor, model data, and qualified Rubber Band print engine
directly from `plugins/auto-pitch`.

## Current candidate — December 10, 2026

POLY **0.1.4**, paired with Auto Pitch **0.5.4**, carries candidate ID
**20261210.1**, the first build meant for outside alpha testers. See the
[tester guide](../../docs/alpha/TESTER-GUIDE.html) and the
[engineering record](../../docs/tuning-candidate-2026-12-04.md).

Both November candidates remain frozen. Candidate 20261126.2 preserved the tested
audio and passed CPU thresholds in an explicit AudioWorkInterval context, but a
96 kHz/64-sample long run had two wall-duration and three completion misses.
Their cause was not established by the separate passing scheduling diagnostic.
Actual DAW/device, listening and distribution acceptance therefore remain open.

This attempt evaluates one host-position snapshot per callback and avoids
creating/feeding inactive neural processing. Neural correction stays unavailable,
saved settings remain compatible, and YIN stays active. No new performance or
host pass is claimed before final-source tests and exact-bundle evidence.

The retained processing changes below require fresh regression qualification
for this candidate; the historical receipt remains in the immutable RC2 package.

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

The shared processor's Extreme Live vocal path now applies the same correction
control grid to both stereo channels, fixing the follower's block-end-only ratio
updates. This is separate from POLY's spectral path and does not establish
independent-microphone or decorrelated-stereo instrument quality.

Neural correction is explicitly unavailable while serialized Neural Pitch
settings remain preserved. The neural frame handoff uses owned snapshots and
stream generations, but render parity, CPU and listening evidence are required
before enabling that correction path.

Polyphonic latency is 4,224 samples (88 ms at 48 kHz). This is a production path,
not a low-latency monitoring mode. Whole-source Transpose-to-Key now reports
ratio-dependent compensation for a fixed interval: choose it while stopped and
restart playback. Its new timing gate requires correlation >=0.98 and alignment
within 3 ms; current candidate results are pending, and continuous transpose
automation is not qualified.

The focused qualification target is `PolyCoreContract`. It verifies the native
`POLY` processor identity, the production polyphonic render contract, and an
end-to-end Auto Key to Auto Pitch correction fixture.

This remains a validation-stage product. The current engine retunes resolvable
spectral peaks; it is not source separation and does not expose separated note
objects. Distribution remains subject to the suite's licensing, listening,
DAW, signing, notarization, and clean-machine gates.

The wrappers now declare MIDI input, restoring the VST3 event-input bus. The AU
explicitly retains its existing `aufx` identity; named-host AU MIDI target and
harmony routing remain unqualified. Real-instrument listening, dense/unequal-level chords, independent
stereo channels and actual DAW playback/bounce remain required. See the
[paired build/freeze workflow](../../docs/tuning-candidate-2026-12-04.md).
