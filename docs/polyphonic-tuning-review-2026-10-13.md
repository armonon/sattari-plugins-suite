# Polyphonic Tuning Review

Updated November 26, 2026. **Keep internal; do not promote to release-ready.** The current
engine is a useful clear-tonal retuner, not an editable, separated-note instrument
analyzer. Improve and qualify the existing path before adding new product claims.

## Candidate 20261126.2 — qualification pending

POLY **0.1.2** and Auto Pitch **0.5.2** now carry a shared candidate ID in compiled
code and macOS Info.plist. POLY starts in polyphonic mode and exposes its own
title/presets. The shared full-mix/polyphonic AutoKey implementation now uses a
fixed audio sample clock, clears evidence on transport reset and falls back to
main-input analysis when an enabled sidechain is silent. New fixtures cover
realtime/offline parity, callback boundaries, stale evidence, allocation and
small-buffer CPU. Results for this candidate are pending.

Candidate 20261126.1 was frozen with passing correctness/wrapper checks and an
explicit CPU limitation: quiet 48 kHz p95 callback durations were approximately
2.9 ms, above the 64/128-sample budgets of 1.333/2.667 ms. Both AutoKey-off and
AutoKey-on cases exceeded budgets, identifying work in the baseline polyphonic
path as a release constraint. Candidate 20261126.2 is the separate optimization
candidate. Its fresh acceptance must include CPU measurements and output
comparison against the preserved 20261126.1 bundles; prior evidence is not reused
as a pass for changed source.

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

Neural correction is unavailable; saved neural settings remain intact while
processing reports YIN. Owned frame snapshots fix the shared-input race, but
neural correction still needs determinism, CPU and real-material qualification.
Fixed whole-source transposition now has ratio-dependent PDC. Set the interval
while stopped and restart playback. The new timing contract gates <=3 ms
envelope alignment with correlation >=0.98, together with FIFO/bypass safety;
the candidate must pass before the previous timing defect is considered closed.

The October 16 final engine candidate already passed its 120-minute-audio soak
without underruns and its callback/native AU API parity checks; those older
failures must not be carried forward as current failures. Those historical passes
also do not approve this new candidate. Actual Logic bounce and human listening
remain open. The wrappers now declare MIDI input to restore the VST3 event-input
bus while explicitly retaining the existing AU `aufx` identity. Named-host AU
MIDI routing still needs acceptance. Clean installation, device stress
and final distribution trust remain required.

For the vocal plugin, scheduler-inclusive 48 kHz Live latency is now documented
as Extreme **4.67 ms**, Ultra **14.56 ms** and Range **24.27 ms**. These are not
POLY latency figures; POLY's spectral path remains 88 ms at 48 kHz.
Extreme Live now applies identical correction-control timing to both channels;
the follower formerly received only the final ratio of each 128-sample block.
Expanded vocal contracts cover all Live profiles and the 44.1 kHz control-grid
boundary. This repair does not close POLY's independent-stereo listening gate.
See the [candidate workflow](tuning-candidate-2026-11-26.md).

## Current Engine

Auto Pitch uses a preallocated, 4096-point phase-locked STFT vocoder with fourfold
overlap. Each resolvable spectral peak gets its own scale/mask correction. A
temporal harmonic-comb tracker avoids letting an independent octave inherit the
wrong note's detune. High Tracking extends the peak band; Tonal Focus uses a
causal harmonic/percussive mask to reduce changes to noise and attacks. Poly
Harmony adds a spectral harmony layer, distinct from four-voice vocal Harmony.

Measured/reported poly delay is 4224 samples: 95.78 ms at 44.1 kHz, 88.00 ms at
48 kHz and 44.00 ms at 96 kHz. That comprises the 4096-sample analysis frame plus
the 128-sample processing quantum, and matches impulse measurement across tested
callback sizes. This is a production/offline path, not a tracking mode. These
sample-rate points are algorithm tests, not CPU or DAW approval.
Mono retune-speed, Humanize, Flex-Tune and Do No Harm controls are disabled while
poly takes precedence; the latency label reports Poly rather than Live.

Source: `plugins/auto-pitch/src/PluginProcessor.cpp` (`polyVocoderFrame`,
`processPolyphonicRetune`), `PolyphonicNotePlan.h`, and `tests/PolyphonicContract.h`.

## Historical October 14 Evidence

The recorded Apple Silicon, neural-enabled build passed **117 checks / 52 actual
processor renders / 0 failures** with `AutoPitchCoreContract --poly-contract`.
The log and executable hash belong to the
[integration evidence](release-evidence/openclaw-integration-2026-10-14/README.md).

Coverage includes all 4096 helper masks, 12-root exclusion cases, exact impulse
PDC across three rates and 64/257/512 buffers, opposing octave detunes, E1/A1/E2
cases, harmonic overtones, five rich synthetic chords, percussion protection,
proportional stereo, arbitrary callback boundaries, state recall and UI mode
precedence. Rich-chord magnitude scores were 0.945-0.952 against the 0.80 gate;
block/recall maximum error was zero. This is not note-detection accuracy on real
recordings or a human timbre score.

## Sattari Suite Integration — November 4, 2026

POLY is now a first-class validation-stage variant in the Auto Pitch suite. The
root build owns `SattariPoly`, produces universal AU and VST3 bundles, and exposes
the product through the authoritative catalog, Hub manifest, website catalog, CI
matrix and launch-contract registry. Its processor implementation is compiled
from the Auto Pitch source so AutoKey, state behavior and retuning fixes remain
shared rather than copied into a divergent fork.

The canonical suite artifacts passed strict codesign verification, pluginval at
strictness 5 for both AU and VST3, and Apple's `auval`. `PolyCoreContract` passed
the complete 117-check / 52-render polyphonic contract and an end-to-end AutoKey
test: a C-major melody was detected, a detuned B3 was corrected, and the
AutoKey-driven output matched a manually keyed processor twin. Catalog sync,
suite structure and generated-manifest tests also passed.

This evidence establishes plugin packaging and deterministic synthetic behavior;
it does not promote POLY beyond internal alpha/validation. Named-DAW workflow,
real-instrument listening, performance, automation/recall, notarization and
clean-machine installation gates remain open.

## Risks and Missing Proof

| Area | Limitation / next evidence |
|---|---|
| Overlapping partials | A peak may represent more than one note. The current engine does not separate their contributions. Test unisons, near-unisons, closely voiced chords and unequal note levels |
| Quiet notes | Peak selection rejects components about 34 dB below the strongest peak. Measure missed-note and false-fundamental behavior across 6/12/24/36 dB level differences |
| Attacks and decays | A causal mask is not an independently reconstructed transient layer. Use piano, plucked guitar, mallets and repeated staccato chords; measure onset preservation and listen for smear |
| Inharmonicity | A strict harmonic comb cannot be assumed correct for every piano, bell or distorted string. Test stretched partials and controlled distortion without declaring every partial another note |
| Stereo | Proportional L/R passed; differing microphone/room channels are not covered. Test correlated and decorrelated stereo, panning stability and mono fold-down |
| Musical identity | Per-peak targeting is not persistent, editable per-note objects. Do not imply that the mono Edit timeline independently retargets every chord note |
| Automation and performance | Add current CPU/allocation measurements, mode/key/mask automation, reset/loop/reopen tests and named-host acceptance for the poly path |

## Upgrade Order

1. **Qualify the current sustained-tonal mode.** Build a cleared, labelled set of
   organs/pads/strings and two-to-four-note instrument recordings, split by
   performer/instrument between development and holdout. Include ambiguity and
   failure cases, not only clean corrected tones. Preserve the current monophonic
   release path and parameter identities.
2. **Improve identity and attacks in an isolated candidate.** Evaluate stable
   fundamental ownership, confidence-based passthrough and linked stereo control.
   Compare transient-protection strategies with the current Tonal Focus baseline;
   keep changes out of the release branch until both objective and blind listening
   results improve. Phase-vocoder research treats phase coherence and transient
   preservation as separate quality problems, motivating this experiment rather
   than proving it will improve our tuner. [Driedger and Muller, 2016](https://www.audiolabs-erlangen.de/content/resources/MIR/00_PCD_AudioLabs/2016_DriedgerMueller_TSMOverview_AppliedSciences_ePrint.pdf).
3. **Treat editable chord notes as a separate offline/ARA project.** It needs
   persistent note identities, manual detection correction, overtone ownership,
   deterministic rerender/cache invalidation, project recall and undo. This is
   more than enabling the existing scale quantizer. Celemony's own documentation
   distinguishes sustained from decaying polyphonic material and limits DNA to
   singly recorded instruments, not independent instrument separation.
   [Celemony algorithm guidance](https://helpcenter.celemony.com/M5/doc/melodyneEditor5/en/M5tour_AudioAlgorithms?env=sonar).

Proposed promotion gates: keep the 117-check contract green; show held-out
per-note accuracy and missed/false-note rates with distributions; demonstrate
no clipping/dropouts, honest PDC and no added callback allocation; retain attacks
and stereo; require level-matched human scores of at least 4/5 for musicality,
artifacts and timing with no severe case. These are proposed acceptance rules,
not results already achieved. Real-instrument material is the next required input.
