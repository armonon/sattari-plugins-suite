# Strict on songs whose tempo moves: measured, nothing shipped (2026-12-19)

**Question.** Groove's beat filter fell behind on songs whose tempo moves, and
`kFlagGrooveFollows` fixed it by letting the filter follow the tempo. Strict keeps the
phase-only filter and a 65-beat median. Does Strict fall behind too, and would Groove's fix
(or shorter smoothing) help?

**Material.** Real songs only. The tune set was 30 FMAK songs plus half of GiantSteps Tempo
(seed 20261218, 341 songs). The held-out half (314 songs, holding all 14 reserved songs) was
**not read**, because no variant earned a judgement.

**Variants of Strict's follow map** (temporary switches, removed):

| | what changes |
|---|---|
| v0 | today: phase-only filter, 65-beat median |
| v1 | the filter also follows the tempo (Groove's fix) |
| v2 | v1 plus a 33-beat median |
| v3 | v1 plus Groove's 17-beat local fit |
| v4 | v1 plus a 49-beat median |

## 1. Against the song's own neural beats (offline, 340 tune songs)

Each song's neural beats run through `makeGrid` (Strict). The error is how far each beat
sits from the line Strict plays.

| tempo moves > 1.5% (167 songs) | median p90 | worst 16-beat window, median | songs that follow |
|---|---|---|---|
| v0 | 38.6 ms | 57.0 ms | 101 |
| v1 | 24.2 ms | 50.5 ms | 119 |
| v3 | 18.3 ms | 48.7 ms | 119 |

By this measure v1 looks like a clear win: 44 songs better by more than 3 ms, 6 worse, and
26 refused songs follow. **It is circular, though: the map is judged against the beats it
follows.**

## 2. Against the music: the real playback at x128/124 (StemDeckStretchCheck, Strict)

The grader marks how far the song's own hits sit from the project grid, on the song's clear
windows (as in sync-timing-2026-12-12).

| | graded | typical | mean | within 20 ms | half-beat slips | sharpness |
|---|---|---|---|---|---|---|
| FMAK (29 songs, not 112318), v0 | 27 | 10.8 ms | 22.2 | 23 | 51/891 | 0.983 |
| FMAK, v1 | 27 | 10.8 ms | 23.3 | 23 | 53/891 | 0.983 |
| GiantSteps tune songs where v1's map differs (63), v0 | 52 | 9.6 ms | 13.9 | 45 | 43/608 | 0.965 |
| same, v1 | 52 | 9.9 ms | 16.5 | 42 | 46/608 | 0.965 |

- FMAK: one song changes by more than 1 ms, and it gets worse (115679, 28.7 -> 57.1 ms).
- GiantSteps: 4 better (best 1317507, 12.6 -> 4.6), 7 worse (122772 71.6 -> 142.0,
  4823439 6.8 -> 58.4, 4162259 4.4 -> 15.3, 368533 18.8 -> 28.6).
- 115664 (one of the refused FMAK songs) is unchanged at 101.5 ms under v1. With the app's own
  tempo it is still refused.

## What it means

Strict does not lag behind the neural beats for want of following: where it follows them
more closely, it moves **away from the music**. So the drift left over is in where the neural
model puts the beats, not in Strict's follow map. Groove's fix is not carried over to Strict.
No new take flag is needed, and old takes are untouched (no code change).

Next lever, if wanted: correct beat placement against the hits (an onset-anchored nudge of
the neural beats, judged against the music the same way), not more following.
