# Stability toward release — 2026-12-17

Branch `songboard-stability` (from `51438ae`). Three pieces: a long-mix soak, the capture
gaps that could sound a block before their stamp, and crash recovery of a take.
Results below say which material each number came from.

## 1. Long-mix soak (`StemDeckSoak`, run by hand, needs real songs)

`StemDeckSoak <song folder> [minutes]`, `SOAK_REALTIME=1`, `SOAK_AI=<n>`, `SOAK_OUT=<dir>`.
Four track channels, a new song on each every 5-minute cycle, three playing with sync
and key lock, a take every cycle (stem prints every other take), a built-in 128-sample
insert on channel 1's vocal stem (gain every 3 s, bypass every 20 s), stem switches,
crossfader, loop and seek, a mid-take load on channel 4, channel 2 stopped, cleared and
reloaded mid-take, an input channel added and removed between takes, AI stems on up to
n songs. Memory (phys_footprint), threads and open files are sampled every second and
at each cycle's "empty point" (all channels cleared). Pass rules R1–R9 are in the
file header, written before the first run.

Results: see section 4.

## 2. Capture gaps: now stamped where heard

`docs/event-stream-schema.md` §6 has the rules. In short:

- **Hosted insert parameters and per-insert bypass** are resolved on the message
  thread and applied at the start of the block they are stamped at, under the chain
  lock, in `HostGraph::processChain` (`InsertMove`, 64-slot queue per chain). A move
  is dropped if the chain was edited in between; a missed lock holds it a block and
  counts it late (`getInsertMovesNotExact`).
- **Session clip launches, stops and releases** are queued to the launcher at the
  block start.
- **A song loaded mid-take**: audio and analysis are each published inside the host's
  callback lock together with their `trackLoad` event. A new `trackLoad` with analysis
  version 0 marks "audio published, analysis to follow"; replay ignores version 0.
- **Adding or removing a channel** is refused during a take (older behaviour). New:
  the app now says why, in the status line, on every path that adds or removes one
  ("A channel can't be added while a take is recording. Stop the take, then add it.").

`StemDeckExactCapture` (contract label), generated click/tone songs, moves made from the
message thread at random moments while an audio thread renders flat out under the
callback lock:

| Part | Result |
|---|---|
| A. 3000 blocks, 436–480 insert parameter and bypass moves | all captured, 0 dropped or late, 0 missed locks, **replay sample-identical** |
| B. 52–61 launches, 18–24 stops, a scene | **replay sample-identical** |
| C. mid-take load into a playing channel, 3 runs | both `trackLoad` stamps equal the first block that used the new audio / analysis, every run |
| D. add/remove during a take | refused, nothing in the stream, reason given |
| E. the editor's own drop and remove paths during a take | status line shows the reason |

On the old code (the new paths switched off): see section 4.
`StemDeckOldTakes` (25 takes recorded at `239424f`): all sample-identical.

## 3. Crash recovery

While a take runs, three journal files sit beside it (`TakeJournal.h`):

- `<take>-journal.json` — paths, channels, rate, how far the take got; rewritten once a
  second by rename. **`"version": 1`.**
- `<take>-journal.sdev` — an intent stream (normal header, schema version as usual,
  count 0) with each move appended once its stamp is final.
- `<take>-journal-events.jsonl` — the performance log, one event per line.

Stop deletes them. After a crash, the app's recovery offer finds the journal through
the autosave's `ACTIVE_TAKE_MEDIA`, and "Recover session and the interrupted take"
calls `stemdeck::takejournal::recover`: repairs every WAV header to the last whole
frame, writes `<take>-intent.sdev` and `<take>-arrangement.json` (through the same
`PerformanceRecorder` code as Stop, marked `recoveredFromCrash`), opens it in Arrange
and deletes the journal.

**One-way door:** the journal files are a new on-disk format. `journal.json` carries
`version: 1`; `recover` refuses any other version. The `.sdev` uses the event-stream
schema and its version. The `.jsonl` has no version of its own; it is read only with
a `journal.json` of version 1.

`StemDeckCrashRecovery` (contract label), generated click/tone song: a child process
records on a real-time-paced audio thread with moves (crossfader, EQ, filter, stem
switches, seek) and is killed with SIGKILL 10–14 s in. Three runs:

| Run | take recovered | stream complete to | moves | replay of the recovered stream vs recovered master |
|---|---|---|---|---|
| 0 | 9.98 s | 7.97 s | 362 | **sample-identical** over 7.97 s |
| 1 | 11.70 s | 11.01 s | 397 | **sample-identical** over 11.01 s |
| 2 | 13.36 s | 13.00 s | 467 | **sample-identical** over 13.00 s |

Found while building it: recovery first came back with 0 moves, because patching the
stream's count through a `MemoryOutputStream` trimmed the file to its header.

Limits: moves from the last 1–2 s before the crash are lost; audio the file system did
not keep is lost; stem prints, the take's MIDI notes, musical-scene records and the
send-return extras are not rebuilt; the recovery popup itself is not driven by a test
(the test calls the function it calls).

## 4. Results of the runs

**ExactCapture on the old code** (the new insert, session and load paths switched off
by a temporary edit, then restored; the commit has none of it): fails as it should.
Insert replay differs from block 8, session replay from block 82, the audio-load
`trackLoad` is missing in all three runs, and the analysis `trackLoad` lands 4–5
blocks after the block that first used it (673 vs 669, 428 vs 423, 526 vs 522).
On the new code: every part passes (section 2).

**StemDeckOldTakes:** OLD_TAKES_OK (all fixture takes sample-identical).
**StemDeckCrashRecovery:** CRASH_RECOVERY_OK (section 3).

**Soak, short pass** (FMAK, 30 real songs from `validation/fmak/corpus/audio`, AI stems
off, offline). Stopped after 2 of 8 cycles so as not to hold the shared build lock:
offline on a loaded Mac it ran at 3.0 and 13.5 wall minutes per 5-minute cycle (stem
prints on even cycles). What it measured:

| cycle | audio min | wall min | footprint at empty point | threads | files | recorder / capture drops | lock misses | take checks |
|---|---|---|---|---|---|---|---|---|
| start | 0 | 0 | 124 MB | 11 | 6 | – | – | – |
| 1 | 5 | 3.0 | 4101 MB | 19 | 11 | 0 / 0 | 0 | master length exact, -12.9 dBFS, 589 events |
| 2 | 10 | 16.5 | 4867 MB | 20 | 11 | 0 / 0 | 0 | master length exact, -12.5 dBFS, 592 events, prints ready |

R1–R4 and R8 held for these two takes. **R5–R7 cannot be graded with 2 cycles** (they
need cycle 4 on). **But the footprint at the empty point is a finding:** with every
channel stopped and cleared, the process holds 4.1 GB after one cycle and 4.9 GB after
two, with AI stems off. Not yet known whether that is caches that level off (decoded
songs, fast-stem lanes, analysis) or a leak. An earlier start of the full run (AI on,
stopped after cycle 1) showed 3.6 GB at its first empty point.

**Still to run** in a quiet window: the full 65-minute soak with AI stems, the
remaining offline cycles (R5–R7) and the 10-minute real-time pass (dropped blocks
against the wall clock). The contract suite was not run on this branch: the parent
session is running it once on the merged code.

## Not covered / follow-ups

- Musical scene launches are still not latched (their queue reads a shared pointer).
- Sandboxed inserts: left for after the `songboard-windows` merge.
- A move made in a plug-in's own editor is still late by the editor poll.
- **Outside a take**, a UI insert move still takes the chain lock on the message
  thread, so a block can miss the lock and play the delayed dry signal (older
  behaviour; ExactCapture part A first failed on this at take start).
- Some dispatcher events never resolve their "heard" stamp and keep a provisional one
  (the journal now treats a stamp older than 2 s as final). Not investigated.
- The full 65-minute soak with AI stems on still needs a quiet machine.
