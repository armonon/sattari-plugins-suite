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

## 5. Memory with everything cleared (`StemDeckMemoryCycle`, run by hand)

**Material:** one FMAK song (`112314.mp3`, full length), AI stems off. Modes: load,
play 30 s and clear; the same inside a take with stem prints; and the same with the
editor open and the take loaded into Arrange. 10 cycles each. After each clear, the
test runs the audio on for 2 s and waits until live malloc holds still for 1 s
(at most 20 s), then reads the process footprint (`phys_footprint`) and live malloc
(`malloc_zone_statistics`).

**Pass rule, set before the fix:** after 10 cycles, the cleared footprint is within
300 MB of cycle 1, and its growth over cycles 2-10 is under 20 MB per cycle.

**Cause: a retained song plus freed memory malloc kept, not a leak.**
- `leaks`: 0 leaks. `heap`: about 430 MB live after clearing (models, preallocated
  buffers). `vmmap`: 1.1-1.5 GB of `MALLOC_LARGE (empty)`, i.e. freed large blocks
  (decoded songs, stems, prints) still dirty and counted in the footprint.
- `DeckPlayer` freed a retired song only at the next publication, so a cleared channel
  kept its last song alive.
- **Fix:** `DeckPlayer::collectRetired()` and `MainPluginProcessor::releaseFreedMemorySoon()`,
  500 ms after a clear or a song replaced: free retired audio and analysis no block
  still uses, then `malloc_zone_pressure_relief` hands free pages back.

| cleared footprint, 10 cycles | before | after | live malloc after |
|---|---|---|---|
| load | 2282-4455 MB, slope +121.7/cycle FAIL | 1262-1583 MB, rise +88, slope **+22.8 FAIL** | 267 MB flat (one-off 384) |
| take + prints | 1322-2260 MB, rise +732 FAIL | 1692-1743 MB, rise +45, slope -0.8 ok | 292-294 MB flat (one-off 542) |
| take + Arrange | not run | 1554-1887 MB, rise +176, slope +16.7 ok | 300-302 MB flat (one-offs 420-680) |

- Live malloc is flat in every mode: nothing grows from cycle to cycle.
- The load run's slope comes from one allocator step (1262 at cycle 3 to 1583 at cycle
  5, then 1583.3 for six cycles running). It fails the rule as written and is reported
  as a fail. It is malloc's high-water mark, not held objects.
- **Load, 20 cycles (2026-12-18):** cleared 609, then 1338-1471 from cycle 2 on
  (two dips, 1052 and 1109). Slope over cycles 6-20: **-6.4 MB/cycle, a pass** by
  the rule set for this run (flat after the one step). The 10-cycle "rise" check reads
  +832 MB there only because cycle 1 came out unusually low.

**Big buffers on their own pages (2026-12-18).** `LargeAudioBuffer.h`
(`stemdeck::largebuf::allocate`): a buffer of 1 MB or more is mmapped and unmapped
when its owner goes, so it never enters malloc's cache. Used for the decoded song
(`_Loading`), the song a print reads back (`StemPrint::decode`, one line), the tempo
export's song (`_Transport`, one line), the chunked reader's cache, AI stem regions
and their accumulators (`StemProvider`). Heap fallback on Windows and on a failed map.
Nothing on the audio thread allocates. Same song, same modes, 10 cycles:

| cleared footprint | before (after fix 1) | with mmap buffers |
|---|---|---|
| load | 1262-1583 MB | 1327-1373 MB (dips 999, 1330; one 1567), slope -27.9 ok |
| take + prints | 1692-1743 MB | 1343-1605 MB (two at 1016), slope -42.7 ok |
| take + Arrange | 1554-1887 MB | 1353-1366 MB (one 1028), slope **+21.0 FAIL** |

- The gain is 100-400 MB, not the 1.2 GB hoped for. The Arrange fail is one low
  cycle 2 (1028); cycles 3-10 go 1366 -> 1353.
- **What is left is still malloc's freed-block cache, from buffers not on this list.**
  Take mode, 3 cycles, `vmmap`: `MALLOC_LARGE (empty)` 789 MB, live malloc 283 MB,
  footprint 1.0 GB. The same run with `MallocLargeCache=0` (an environment switch, set
  before launch): **cleared 237 MB** (352 on one cycle), peak 1.6 -> 1.1 GB. So it is
  not held memory, and it is reused next load. Which allocations fill that cache is
  not yet known (candidates: analysis and waveform vectors, the fast-stem whole-track
  run, print output blocks, recorders). Finding them needs malloc stack logging and
  touches files beyond the buffer owners; stopped there as asked.
- The switch cannot be set by a plug-in. For the stand-alone app it could go in the
  bundle's `LSEnvironment`; not done, and its CPU cost is not measured.
- Checks after the change: `StemDeckStemPrint` STEM_PRINT_OK, `StemDeckReplayHash`
  REPLAYHASH_OK, `StemDeckLongAudioTest` LONG_AUDIO_STREAM_OK, Blocks Arrange
  (`StemDeckEditorRender ... arranger 0 blocks-arrange`) exit 0, -112.8 dB after the
  blend. Generated audio except the memory runs.
- The 4.9 GB the soak saw after cycle 2 (4 channels) was before this fix; the soak has
  not been rerun.

## 6. `StemDeckMasterAlignment` failing under load

It failed once in the parent's suite run (-j2, busy Mac). Two causes, both found:
- **The test drove `processBlock` without the callback lock.** Every JUCE host holds it
  (AudioProcessorPlayer, the AU and VST3 wrappers), and `stopMasterRecording` relies on
  it to keep an in-flight block apart from the stop. Without it, a stop landing mid-block
  reopened the master capture and the tail came out wrong (the last 427 samples, or a
  block short). The test now holds it; `MA_HOST_LOCK=0` drops it.
- **The stop waited at most about 130 ms for the tail.** A busy Mac can hold the audio
  thread back longer, and then what a master plug-in held was written as silence. It now
  waits up to 1 s while callbacks were running in the last second (the tail normally
  lands in a few ms). The stop records how much of the tail the fallback wrote
  (`getLastMasterTailFallback`), and the test says so in plain words if it happens.
- New case: the audio thread stalls 300 ms at the stop. Fails on the old wait (the
  insert's 300 samples written as silence), passes now.
- Own-thread insert case, 30 runs each (`MA_REPEAT=30`): with the host lock 0 of 30
  fail; without it 1 of 30 (7 of 30 with the old wait as well). Generated signals.

## 7. A knob move on a hosted plug-in could make a block miss its chain

Found when ExactCapture part A failed once on a clean build (1 missed chain lock in
3000 blocks; replay differed from that block). `HostGraph::resolveInsertMove`, run on
the message thread for every knob or bypass move, took the chain's graph lock while
the audio thread try-locks it. Same for `setPluginParameterByStableId` (moves outside
a take) and the latency, bypass and name queries. Now each chain has an `editLock`:
everything that changes a chain's structure takes it before the graph lock, and those
readers take only `editLock`, which the audio thread never touches. After: ExactCapture
3 of 3, MasterAlignment, StemPrint and OldTakes pass. Still on the graph lock off the
audio thread: `createState` and `capturePrintChain` (saving plug-in state, at take
start and save).

## 8. Two flaky contract tests after the merges (2026-12-18)

Both showed up after merging `codex/iphone-studio` (975cd63, then 27a4d4d).

**`StemDeckStemPrint`, Morph EQ case, 2 of 4 runs.** Morph EQ (Minimal Audio's VST3)
opens at 31 or 49 samples of latency per instance, at random, and stays there (running
it does not move it); the two modes do not sound alike. The print opens its own copy.
When that copy came up in the other mode than the live insert, the print missed the
take: -63.2 dB whole take, -45.7 dB at the bypass, against -110 dB when they agree.
Logged on 4 runs: both failures were a 49/31 or 31/49 pair, both passes 31/31.
**Fix:** `stemprint::prepareInserts` opens up to 8 copies until each insert reports
its take-start latency (the merge's `InsertChain::latencyMatchesTake()` was computed
but unused). 6 of 6 full runs pass after (-110.2 dB), with the live insert at 31 and
at 49. If no copy matches, the last one prints (close, not exact). Generated tones,
one plug-in.

**`StemDeckAnalysisHold` part J, 1-2 events dropped in 3 of 4 runs.** The drop was in
the take's performance log (`PerformanceRecorder`), not the event stream (the replay
stayed sample-identical when run alone). The audio thread only try-locks that log, and
the take journal (section 3) copied it under the same lock every few seconds, so a
block landing during the copy lost its event. My bug, from the journal.
**Fix:** `copyEventsFrom` takes no lock: during a take the vector is reserved once and
only appended, and `eventCount` is published (release) after each entry. 5 of 5 runs
after: 0 dropped, replay sample-identical; `StemDeckCrashRecovery` passes.
Left: a message-thread `logEvent` still takes the lock briefly, so a drop remains
possible when the UI logs at the same moment as a block; not seen in these runs.

**Contract suite on 7871e81 (merges of 27a4d4d plus both fixes): 99 of 99.**

## Not covered / follow-ups

- Musical scene launches are still not latched (their queue reads a shared pointer).
- Sandboxed inserts: left for after the `songboard-windows` merge.
- A move made in a plug-in's own editor is still late by the editor poll.
- ~~Outside a take, a UI insert move still takes the chain lock~~ fixed, see 7.
- Some dispatcher events never resolve their "heard" stamp and keep a provisional one
  (the journal now treats a stamp older than 2 s as final). Not investigated.
- The full 65-minute soak with AI stems on still needs a quiet machine.
