# Perform surface and mixer, 2026-12-17

Branch `songboard-perform-mixer`. What was built, what it was checked on, and what was not.

## What changed

- **Zoomed waveform strip** (`BlocksWaveView.h`, `BlocksWaveModel.h`), on top of the board.
  Two lanes, the crossfader's two ends, mirrored about one line so the kicks of A and B
  can be lined up by eye. Bar and beat lines and bar numbers come from
  `getDeckBeatGridLines`, the same warp markers the audio plays from. The playhead is fixed
  at one third, and the picture scrolls under it. +/- zoom. A drag moves the picture only,
  and letting go is ONE dispatched seek (`seekDeckSeconds`), so a take holds one move, not
  hundreds. Hidden while no song is loaded (an idle board stays calm). Height 80 px at
  1280x800, 108 at 1680x1050, 62-108 by window height.
- **Section marks** (`songSections`, `sectionJump` in `BlocksWaveModel.h`; `StructureAnalysis.h`).
  On the channel's position line on the board and on the channel page, plus a row of named
  parts on the channel page headed "Best guess" ("No sections found" when there are none).
  A tap seeks through the dispatched seek: stopped, it lands on the section's bar line;
  playing, it lands at the same place in the bar so the beat does not slip.
  **Found on the way: sections never appeared for any song longer than a minute.** Such
  songs are streamed, so the old `segmentStructure` saw an empty buffer. The bar loudness is
  now measured in the same worker pass that draws the zoomed waveform (`finePeaks` in
  `MainPluginEditor_Decks.cpp`). Where the beats stop two bars or more before the end, the
  sections stop there too, and no "Outro" is invented over beatless audio.
- **Mixer** (`MixerView.h`): per channel Gain, High, Mid, Low, Filter, the four stem levels,
  Level with a real meter and a dB scale, Mute, Solo. Inputs and instruments get High, Mid,
  Low, Filter and Level too. Tracks go through their captured parameters
  (`deckXHigh/Mid/Low/Filter`). Inputs and instruments go through `setInputEqDispatched` /
  `setInputFilterDispatched`, so takes capture every move.
- **Meters** (`MainPluginProcessor.{h,cpp}`): `getChannelMeter (slot, ch)`, one relaxed atomic
  per channel side, written in the audio thread after each channel body. Peak hold with a
  24 dB/s fall measured in time, not per block (the old one fell per block, so a 64-sample
  buffer fell 8x faster than a 512 one). The instrument meter on the board was a constant
  60%; it is now the real level.
- **Drawing** (`BlocksPaint.h`, `FrameClock`): board, mixer and channel page now refresh from
  the display's refresh (`juce::VBlankAttachment`), at most about 80 a second, 15 when the
  processor is under CPU pressure, with a 30 Hz timer when no display refresh arrives. The
  waveform is drawn once into cached 256 px tiles; a frame that only moves draws none, and a
  scroll draws one new tile per lane per 256 px. The playhead is smoothed (`SmoothHead`)
  between the audio's block-sized position updates. Views are opaque, so a child repaint no
  longer repaints its parent. No graphics-chip code: the measurements below did not call for it.
- **Small fixes found by the checks:** the compact bar's crossfader was 22 px tall (its label
  took the other half of a 44 px cell); it is now 28. In a narrow column, the Level control
  read "Le..."; the word is now left out when it does not fit (the accessible name still
  says Level). The zoomed waveform threw its whole tile cache away every frame while sync
  nudged the song's speed; the drawn speed is now held in 2% steps with a 3% margin.

## Measured: drawing, before and after

`StemDeckPerformSurface --measure W H songA songB`. Real window, real processor, two
real songs (FMAK 112314 + 112315) playing at real-time pace. Old and new binaries were
run interleaved on the same Mac (load 7-8). Paints are counted at the editor.

| 1280x800 | paints/s | frame gap p95 | paint ms p95 | UI thread painting |
|---|---|---|---|---|
| board, before | 11.8-12.1 | 117 ms | 1.3-1.4 | 1.0% |
| board, after | **60.4** | **18.2 ms** | 1.2-1.3 | 4.3-4.9% |
| mixer, before | 9.6 | 117 ms | 1.0 | 0.7% |
| mixer, after | **60.4** | **18.3 ms** | 1.1 | 3.7% |
| channel page, before | 11.2-11.4 | 117 ms | 1.3-1.6 | 1.0% |
| channel page, after | 17.4-18.0 | 101 ms | 1.4-1.5 | 1.2-1.3% |

The channel page paints only when something on it moves: the beat counter, and stem
playheads that cross one pixel about every quarter second on a 3.5-minute song. Before,
it was told the position ten times a second, so a move showed up to 100 ms late. Now each
screen refresh reads the position, and a move is drawn on the refresh it happens. It is
not a 60 fps page because nothing on it moves 60 times a second.

At 1680x1050 the same: board and mixer 60.4-60.5 paints/s, paint p95 1.1-1.3 ms. The UI
thread's message wait (how long a posted message waits) did not grow: p95 4.7-7.3 ms
after against 4.8-8.3 before at 1280x800. One paint costs about 1 ms, about 6% of a
60 Hz frame, so the graphics chip is not needed, and it would bring host-specific risk
inside plug-in windows. Not measured: a Retina scale of 2 (the tool runs at scale 1),
and inside a real DAW host.

## Checked, and on what

- `StemDeckPerformSurface` (new, in ctest and the contract label): generated songs with
  known beats and parts, through the real editor and processor. It checks: the idle board
  has no strip; each lane draws exactly the processor's beat lines (to 1 us) and the
  drawn kicks rise on those lines; 60 moving frames draw 2 new tiles; bar lines are in the
  picture; a drag is one captured seek; the five generated parts are found, each on a bar
  line; a tap jumps there stopped and playing, through the captured seek, and the channel
  page lists the parts; the mixer's EQ and filter on a track, an input and an instrument
  reach the sound and the take; meters are real and fall 24 dB/s at 64 and 512 sample
  blocks; and four songs + input + instrument + idle at 1280x800, 1680x1050 and 1024x630
  leave nothing clipped, covered or too small. It also checks that loading songs and
  resizing while the mixer is showing, then going to Perform, shows the board with its strip.
  **Generated audio only.**
- `StemDeckBlocks` (pure checks: sections, jump, smooth playhead, meter scale, the beat stop
  rule), `StemDeckStructureTest`, `StemDeckBlocks_*` and `StemDeckSource_*` renders,
  `StemDeckRtSafety` (callback p99 4.7 ms against a 10.7 ms budget), `StemDeckReplayHash`.
- Pictures looked at: board, channel page and mixer at 1280x800, 1680x1050 and 1024x630,
  with two channels and with six (four songs, an input, an instrument), long song names,
  and stems still separating.
- Real music: only the drawing measurement above (two FMAK songs). Section marks and the
  zoomed waveform have **not** been judged on real songs.

## Found, not mine to fix (timing owner)

On the generated 128 s songs, the beat lines the processor plays from are about 0.75 s
apart while it reports 120 BPM (the song is made at 120 BPM, kick every 0.5 s); about half
the lines fall between kicks. On the 24 s grooves in `StemDeckEditorRender` the lines are
right (0.5 s). The strip draws what the audio uses, so it shows this faithfully. It is a
question for `TrackAnalysis` / the warp markers, and is not proven on real music either way.

## One-way doors

None. No saved state, session field or file format changed. The meters are read-only
atomics. Old takes replay as before (`StemDeckReplayHash`).
