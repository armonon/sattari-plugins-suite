# Export on the Mac (2026-12-17)

The Export page replaces the Export Center pop-up. It opens from the master page's
Export button and whenever an export is started from Arrange.

## What each export writes

| Export | Files |
|---|---|
| Final mix | One stereo WAV, master included. At another tempo too. |
| Mix stems | A folder: one 32-bit float WAV per stem or whole channel, `Mix before limiter.wav`, `Read me.txt` |
| Ableton Live set | A folder: `<name>.als`, `Samples/Imported/*.wav`, `Read me.txt` |
| Tracklist and cue sheet | `<name>.cue` and `<name> tracklist.txt` |

### Mix stems and the master
Every stem has the same start and length as the mix. The master level, filter and space
are in them, because those are linear: applied to each stem they add up to the same sound.
Auto master, the limiter and the export loudness react to the whole mix, so they are in no
stem. The job adds the stems up itself and refuses to keep them if they are further than
-60 dB from the mix. Silent channels are left out and counted.

### The Live set
- One track per stem and channel ("Vocals A", "Vocals B"); a blend needs both at once and a
  Live track cannot overlap itself. Two overlapping blocks of one channel get a second track.
- Clips are warped to the tempo curve of the take, so a changed tempo in Live re-times all.
  Drums use Beats, bass and vocals Tones, everything else Complex.
- Up to 8 bars of extra audio each side, so an edge can be pulled out in Live.
- Arranged fades are clip fades. Performed level moves are volume automation.
- EQ and filter moves are in the audio. A block with echo or reverb is rendered whole, tail
  included, with nothing to pull out.
- MIDI goes across as sound. The master is not in the set.
- Paths are relative to the set's folder. Colours are the nearest of Live's 70.

`AbletonSet` is the one writer, used by the phone export too. The phone's clips stay
unwarped as before; its colours now come from all 70 of Live's, not 14.

### Handover times
A track takes over at the moment its share of the mix (levels, fades, mutes) passes the
current track's and stays ahead for 4 seconds. A track that never takes over is listed as
"also in the mix". Mic, MIDI and the send return are not tracks. The cue sheet names the
last exported mix and uses its tempo, unless the arrangement has been edited since.

## Cancel
Cancel deletes the job's own new folder. The mix is written to a temporary file and only
then put in place, so a cancelled or failed export leaves an existing file as it was.

## Where the code is
`BlocksExportView.h` (page), `MainPluginEditor_Export.cpp` (arrangement to export
descriptions), `ArrangementExportJobs` (stem and Live set jobs), `ArrangementMixdownJob.h`
(the renderer, with progress and cancel), `AbletonSet`, `MixTracklist.h`, `SessionExport.h`.

## Checks
`StemDeckDesktopExport [picture folder] [song A] [song B]` performs a take, presses the
page's buttons and reads every file back. `StemDeckExportTest` covers cue and handover rules.

## Results (2026-12-17)

| Check | generated two-track take | two real songs (FMAK 121208 + 115668, 100 s take) |
|---|---|---|
| stems against "Mix before limiter.wav" | -143 dB | -144.1 dB |
| same after an edit, master filter and auto master on | -142.4 dB | -142.7 dB |
| exported mix against the stems sum (below the ceiling) | -115.4 dB | not run (generated-only check) |
| Live set played by a stand-in player from its own clip numbers, against the stems | -62.5 dB | -63.8 dB |
| same, edited, echo on Other | -64.7 dB | -64.0 dB |
| cue sheet: two tracks, first at 0, handover | 00:56, edited 01:04 (+8 s) | two tracks, valid times |
| cancel: old mix file kept, no new folders | yes | yes |

The real-song run used the stems the app made for the songs in that run, not
neural stems; the generated run loads true stems. The Live set figures are from the
stand-in player in the test, not
Live. Regression tests run with it: `StemDeckExportTest`, `StemDeckTempoExportJob`,
`StemDeckExportLoudness`, all passing.


## Not checked
- Ableton Live has not opened a set. Live was running with the owner's own session, so it
  was left alone. The structure follows sets shipped with Live 12.4.
- Live's own stretching in each warp mode has not been heard. The stand-in player reads the
  warp markers at the set's own tempo, where nothing is stretched.
- The cue sheet has not been opened in another program.
- The phone app has not been built with the shared writer.
- No listening test.
