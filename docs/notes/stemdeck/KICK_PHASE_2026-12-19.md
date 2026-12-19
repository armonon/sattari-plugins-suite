DSP beat phase from the kicks ("(b)"), 2026-12-19. NOT SHIPPED.

Question: after the DSP tempo curve was held within 15% ("(a)", kMethod 3), some songs lock
half a beat off. Can a kick-band check pick the right half (shift the beats half a beat when
the kicks sit on the off-beats)?

Material: 30 FMAK + 625 GiantSteps Tempo previews (real music). Split with seed 20261218:
tune set 341 songs (FMAK + half of GiantSteps), held-out set 314 (the other half, holding
all 14 reserved songs). Thresholds were chosen on the tune set only; the held-out set was
read once, for the setting chosen in advance.
Reference: our neural beats. F = beat F-measure of the DSP beats against them; "off" = F
against the half-beat-shifted neural beats >= 0.5; "lost" = neither.
Regression = on-beat before the curve fix, not on-beat now.

Measures, per song, from the DSP beats:
- flux ratio: kick-band (30-150 Hz) onset flux on the off-beats / on the beats.
- decay ratio: kick-band energy drop over 130 ms after the off-beats / after the beats.
Rule tried: shift half a beat when flux ratio > r and decay ratio > d.

Tune set, 341 songs           mean F  median  on   off  lost  regressions
before the curve fix          0.541   0.521   178  64   99    -
(a), shipped                  0.588   0.670   208  76   57    17
flux > 1.5                    0.610   0.696   217  67   57    22
flux > 1.0 and decay > 2.0    0.609   0.695   219  65   57    27
flux > 2.0 and decay > 1.3    0.601   0.682   213  71   57    17   (chosen: only one not above 17)

Held-out set, 314 songs
before the curve fix          0.536   0.536   169  67   78    -
(a), shipped                  0.581   0.664   194  83   37    14
flux > 2.0 and decay > 1.3    0.587   0.666   197  80   37    16
(for the record, not chosen: flux > 1.5 gives 0.610 / 0.694 / 20 regressions)

Ship rule (all must hold): shown tempo unchanged (held: 0 songs differ); mean and median F
no worse than (a) on held-out (held); regressions fewer than (a) (16 > 14: FAILS); off-beat
locks no more than before the curve fix (80 > 67: FAILS).

Why it cannot pass: of (a)'s 17 tune-set regressions, 12 went from on-beat to LOST, not to
the off-beat. Moving the phase cannot recover those. And the kick checks are fooled by
off-beat bass (e.g. 1626348: flux ratio 1.62 with the neural beats on the other phase), so
every setting that fixes off-beat locks also makes new ones. F gains are real (+0.02 mean)
but come with more regressions than (a). The next step would have to be the tempo, not the
phase: most lost songs have a wrong DSP global tempo that the old wide curve rescued.

Code: not committed. The measuring patch (switches in TrackAnalysis.cpp, --dsp-variants
tool) is kept outside the repo.
