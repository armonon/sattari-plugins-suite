# Live per-stem pitch through Rubber Band (2026-12-19)

## The fault

A stem pitched apart from its channel (Track tools, stem pitch) played live through
the granular key lock. Its grains restart from the source every hop (about 43 Hz at
44.1 kHz), so the output sits on lines f x tempo + k x 43 Hz. A low note cannot be
moved a few semitones that way. On generated tones (`StemDeckStemPitch granular`), a
110 Hz bass pitched -2, -5 or +3 st came out 41 to 300 cents off; at its own tempo it
did not move at all (the pitch it was asked to leave).
The unpitched stems beside it were off too, up to 50 cents for a 660 Hz tone, because
the whole channel went through the granular path as soon as one stem was pitched.

Stem prints and row-pitch re-drives were fixed on 2026-12-18 (`setStemAloneRender`:
one stem alone goes through Rubber Band). Live playback was not.

## The change

`DeckPlayer` keeps two more Rubber Band stretchers (`kPitchedStretchers`), made in
`prepare` with the same options and maximum block as the main one. When one or two
stems are pitched apart from the channel:

- each pitched stem is fed to its own stretcher, at that stem's pitch;
- the other stems go to the main stretcher, at the channel's pitch;
- all of them are fed from one read cursor, in the same frames, at the same tempo,
  primed with their own start pad and their own start delay dropped, so their outputs
  start at the same input sample. They are summed before the EQ, filter and fader;
- a stem starting or stopping its pitch restarts every stretcher from the audible
  playhead, as a seek does. Moving a pitch that is already set only changes that
  stretcher's pitch scale.

Nothing is allocated, locked or read from disk on the audio thread. The path adds no
latency: like the main stretcher, it reads ahead and drops its start delay, and
`timeStretchLatency` stays 0.

Still granular: three or four pitched stems at once, and a channel with stem effects
running (a stem filter, a stem echo send or a stem plug-in, i.e. the isolated stem
capture in `TrackDeckBody`). Both are as before.

## Old takes (one-way door: a new stream flag)

`kFlagCoherentStemPitch` (0x0008) goes in a stream's header from now on.
`adoptStreamRules` reads it: a stream without it (every take before this change)
replays pitched stems through the granular path, as it sounded. New takes replay
through the new path. Old builds ignore the flag, so a new take opened by an old build
plays pitched stems granular; nothing else differs.

## Measured (generated tones only, `StemDeckStemPitch`)

A 110 Hz bass pitched, a 660 Hz music stem beside it unpitched. Each is read on its own
spectral peak (3 s window, about 1 cent resolution).

| Case | bass, new | bass, old | music, new | music, old |
|---|---|---|---|---|
| tempo 1, stem -2 | +0.09 c | +200.0 c | -0.01 c | -0.01 c |
| x1.024, key lock +2, stem -2, synced | -0.05 c | +41.0 c | -0.01 c | +48.7 c |
| x0.9376, key lock, stem -2 | +0.09 c | +88.4 c | -0.01 c | +4.9 c |
| x1.024, key lock +2, stem -2, free | -0.05 c | +41.0 c | -0.01 c | +48.7 c |
| x0.96, key lock +2, stem -5 | -0.04 c | +229.3 c | -0.01 c | -50.0 c |
| tempo 1, stem +3, free | -0.06 c | -300.0 c | -0.01 c | -0.01 c |

The test fails on the old path (bound 10 cents for both stems). Clicks in a pitched stem
beside an unpitched one land 0.16 ms (x1.024, +2, stem -2) and 0.57 ms (x0.9376, stem
-5) after the locked position. The old path gave 0.50 ms and 6.1 ms. The whole channel
through the main stretcher gives -0.38 to 0.19 ms. Bound: 2 ms.

Not measured: real songs, CPU cost of the extra stretchers on a busy Mac, and how the
restart sounds when a stem's pitch is switched on mid-song (the stretchers start again
from the playhead with no crossfade; the old switch from Rubber Band to granular had
none either). No listening test.
