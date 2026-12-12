# Polyphonic Tuning Review

Updated October 14, 2026. **Keep internal; do not promote to release-ready.** The current
engine is a useful clear-tonal retuner, not an editable, separated-note instrument
analyzer. Improve and qualify the existing path before adding new product claims.

## Current Engine

Auto Pitch uses a preallocated, 4096-point phase-locked STFT vocoder with fourfold
overlap. Each resolvable spectral peak gets its own scale/mask correction. A
temporal harmonic-comb tracker avoids letting an independent octave inherit the
wrong note's detune. High Tracking extends the peak band; Tonal Focus uses a
causal harmonic/percussive mask to reduce changes to noise and attacks. Poly
Harmony adds a spectral harmony layer, distinct from four-voice vocal Harmony.

Measured/reported poly delay is 4096 samples: 92.88 ms at 44.1 kHz, 85.33 ms at
48 kHz and 42.67 ms at 96 kHz. This is a production/offline path, not a tracking
mode. These sample-rate points are algorithm tests, not CPU or DAW approval.
Mono retune-speed, Humanize, Flex-Tune and Do No Harm controls are disabled while
poly takes precedence; the latency label reports Poly rather than Live.

Source: `plugins/auto-pitch/src/PluginProcessor.cpp` (`polyVocoderFrame`,
`processPolyphonicRetune`), `PolyphonicNotePlan.h`, and `tests/PolyphonicContract.h`.

## Fresh Evidence

The current Apple Silicon, neural-enabled build passed **117 checks / 52 actual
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
