# Local changes

## On-demand changing-ratio phase geometry (2026-12-04)

`src/common/BQResampler.{h,cpp}` calculates the current phase record on demand
for `RatioOftenChanging`. Previously each ratio change rebuilt a table with one
record per numerator step, potentially approaching 192,000 entries. The record
uses the same integer and ceiling expressions; the numerator remains the phase
grid size for both the new state and its crossfade predecessor. Fixed-ratio
filter tables, prototype interpolation, phase remainder, sample accumulation,
crossfades and reset behavior are retained.
Changing-ratio states also stop reserving storage for the now-unused phase
tables; their audio-buffer reservations remain unchanged.

The constructor also initializes the unused fixed-ratio prototype length to zero
so copying a fixed-ratio resampler does not read an indeterminate integer. The
contract compares candidate fixed-copy continuation with the non-copied original
stream, avoiding that undefined read in the retained oracle.

`RubberBandDynamicPhaseContract` compares complete resampler behavior with a
literal, independently retained copy of the pre-change implementation in
`plugins/auto-pitch/tests/oracles/bq_phase_table`. Exact PCM, counts, effective
ratios and state transitions are independent gates from signed-plugin deadline
qualification. This removes unused geometry work without lowering filter quality
or changing ratio precision.

## Exact rational-search acceleration (2026-12-04)

`src/common/mathmisc.cpp` collapses consecutive identical Farey-search updates
using exponential and binary search over the original branch predicate. The
original epsilon, return selection and penultimate endpoints are preserved;
integer-valued doubles are bounded to their exact range, with the original
single-step path retained outside that proof domain. No ratio snapping,
denominator-limit reduction, filter-quality change or resampler-state change
is introduced.

The original search could approach its 192,000-denominator limit while a vocal
correction ratio relaxed toward unity during silence. A sampled profile of the
signed candidate identified this work inside `BQResampler::pick_params` as the
dominant long-silence callback cost. `RubberBandRationalContract` compares exact
numerator/denominator results against the original implementation, including
epsilon boundaries, near-unity values and multiple denominator limits. Full
plugin audio, callback-deadline and soak qualification remain separate gates.

## BQ resampler fractional phase carry (2026-10-16)

`src/common/BQResampler.{h,cpp}` preserves the fractional input-frame position
when changing between rational phase grids. Previously `state_for_ratio` rounded
to the new grid and clamped its upper edge. Repeated changes, especially returns
to unity's one-phase grid, discarded timing fractions and caused cumulative
output-length error. A remainder now travels with each resampler state; the
changing-ratio prototype interpolation also renders that remainder.

Regression: `AutoPitchResamplerPhaseContract`, defined by the Auto Pitch build,
compares output-count drift after warm-up over 10,000 alternating ratio blocks,
for three near-unity ratios and mono/stereo. The original implementation fails
all six cases (1,152–3,456 additional missing samples); the patched implementation
has less than two samples of additional error. This is a local patch, not a claim
of an upstream release or approval. Preserve it when updating the vendor tree,
and run the full Auto Pitch audio/latency/soak qualifications as well.

## Reset and frame accounting (2026-10-16)

`BQResampler::resampleInterleaved` starts from clean audio/phase state after
`reset`, rather than copying the old crossfade state. A matching fixed-ratio
filter is reused without reconstruction; changing-ratio states restart with
fresh geometry while retaining vector capacity. The phase contract also checks
reset-versus-fresh exact equality, including a return to unity before reset.

`R3Stretcher::consume` advances `StretchCalculator` once per emitted analysis
frame, after checking input availability, rather than once per consume call.
This corrects accounting for calls emitting zero or multiple frames. Full-session
underrun qualification remains required; this patch is not itself a passing soak.
