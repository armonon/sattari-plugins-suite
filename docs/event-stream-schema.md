# StemDeck Event Stream — schema v1 (ACCEPTED)

**Status: implemented 2026-08-09; schema v1 is enforced by deterministic contracts.**
Types/storage, pinned analysis, all 58 parameter/trigger families, stable hosted-plugin
parameter IDs, and the fixed-block replay/hash gate are live. Rendering currently
uses processor-owned event application with APVTS as its host-automation mirror;
the resulting fresh-processor replay is sample-identical at the recorded block size.
Changing anything below breaks both the live
surface and the arrangement editor — see §10 for what is safe to change and what is not.

---

## 0. Review record

The five questions this document actually turns on, and the answers given.

| # | Question | Decision |
|---|---|---|
| 1 | Capture **intent** (gestures replayed through the engine) rather than resulting audio? | **Yes** |
| 2 | Address targets by **opaque id**, never list index? | **Yes** |
| 3 | §6.2 — pin the analysis actually used, via `trackLoad` carrying `contentHash` + `analysisVersion`, with the refined analysis written into the session? | **Yes, as proposed** |
| 4 | Require **cross-block-size** bit-identity? | **No** — the hash test fixes a block size |
| 5 | Closed, append-only vocabulary; refuse unknown enum values on load? | **Yes** |

Q3 is the one that decides whether A1 can pass at all: neural refinement lands
asynchronously (measured 0.6-5s by `StemDeckLoadLatency`, and previously not within
30s), so a replay that recomputes analysis diverges *intermittently* rather than
cleanly. Q4 was the most expensive line in the document; answering no keeps
per-block-dependent DSP legal.

This is the **one-way door**. Every control in the live surface writes to this stream,
and the arrangement editor is a deterministic replay of it. Changing it after either
half is built breaks both. It is written down first deliberately (§A1 of the
"Solid Live Play" brief).

---

## 1. Why the existing event log cannot be used

`PerformanceEvent` (ArrangementBuilder.h) is **stringly-typed** —
`{sample, timeSeconds, type, deck, parameter, value, path, details}` with everything
after `deck` a `juce::String`. That is serviceable as a *log*, and unusable as a
*replay source*:

- `value` is a formatted string (`"0.7350"`), so replay re-parses a lossy decimal —
  a float that round-trips through 4 decimal places **will not reproduce sample-identically**.
- No schema version, no event id, no ordering guarantee between events at the same sample.
- No representation for structural changes (channel add/remove) or for FX chain edits.
- `deck` is an `int` index; once channels are addable/removable/reorderable, an index
  silently refers to a different channel after any mutation.

So v1 is a new type, not an extension. The old log stays as a human-readable export.

---

## 2. Core principles

1. **Capture intent, not audio.** An event records *what the user did*, never the
   resulting sample values.
2. **Exact values only.** Numeric payloads are stored binary-exact (`float`/`double`/
   `int64`), never formatted text. This is what makes bit-identical replay possible.
3. **Master-clock timestamps.** `atSample` is on the session master clock, monotonic,
   never wall-clock.
4. **Stable identity.** Targets are addressed by opaque id, never by list position.
5. **Total order.** `(atSample, seq)` is a total order over the stream. `seq` breaks
   ties for events in the same block so replay order is deterministic.
6. **Closed vocabulary.** `EventType` and `ParamId` are enums, not free strings.
   Unknown enum value on load ⇒ refuse the file (never guess).

---

## 3. Identity

```cpp
using ChannelId = juce::int64;   // stable for the channel's lifetime; never reused
using InsertId  = juce::int64;   // stable per FX insert instance
using TrackRefId = juce::int64;  // entry in the session's source-material pool
```

**A channel's id is assigned at creation and never reused, even after removal.** Index
is a view concern; the stream only ever refers to ids. This is the fix for "deck 2"
meaning something different after a removal.

### Scope — where a parameter applies

```cpp
struct Scope {
    enum class Kind : juce::uint8 { master, channel, stem, insert };
    Kind      kind      = Kind::master;
    ChannelId channel   = 0;   // channel/stem/insert scopes
    juce::uint8 stemLane = 0;  // stem scope: 1=drums 2=bass 3=music 4=vocals
    InsertId  insert    = 0;   // insert scope
};
```

One `Scope` covers the master / channel / stem / insert hierarchy the FX panel (§B4)
and the master-stem console (§B2) both need. A "mute all drums" gesture is **four
stem-scope events**, not one special-cased master event — replay stays uniform.

---

## 4. The event

```cpp
struct Event {
    juce::int64  atSample = 0;   // master clock, monotonic
    juce::uint32 seq      = 0;   // tie-break within the same sample; strictly increasing
    EventType    type     = EventType::param;
    Scope        scope;
    Payload      payload;        // tagged union, see below
};
```

`seq` is global and monotonic across the whole session, so `(atSample, seq)` is a
total order even when a gesture writes several events in one block.

### 4.1 Event types

```cpp
enum class EventType : juce::uint8 {
    param,            // a continuous or discrete parameter changed
    transport,        // play / stop / cue / seek / loop / beat-jump
    channelAdd,       // structural
    channelRemove,
    channelReorder,
    trackLoad,        // a TrackRef was loaded into a channel/stem lane
    trackClear,
    insertAdd,        // FX chain structure
    insertRemove,
    insertReorder,
    marker,           // take marker / hot cue set
    tempoPoint,       // retroactive tempo-lane edit (§B3)
};
```

### 4.2 Payloads

```cpp
struct ParamPayload {
    ParamId id;              // enum — closed vocabulary
    double  value;           // EXACT. never a formatted string
    GestureFlag gesture;     // none | begin | end   (see §5)
};

struct TransportPayload {
    TransportAction action;  // play|stop|cue|cueRelease|seek|loopOn|loopOff|beatJump
    double positionBeats;    // where, in beats (seek / jump / loop bounds)
    double lengthBeats;      // loop length / jump distance; 0 when unused
};

struct ChannelAddPayload    { ChannelType type; ChannelId id; juce::uint8 slotIndex; };
struct ChannelRemovePayload { ChannelId id; };
struct TrackLoadPayload     { TrackRefId track; juce::uint8 stemLane; };
struct InsertAddPayload     { InsertId id; juce::uint32 pluginUid; juce::uint8 position; };
struct InsertReorderPayload { InsertId id; juce::uint8 fromPos, toPos; };
struct TempoPointPayload    { double atBeat, bpm; };
```

**`channelAdd` carries the id**, so replay recreates the same id rather than minting a
new one — otherwise every later event addressed to that channel misses.

### 4.3 ParamId (closed enum — extend by appending only)

```
gainStem, stemMute, stemSolo,          // stem scope
channelGain, channelMute, channelSolo, // channel scope
eqLow, eqMid, eqHigh, filter,          // channel or stem scope
pitchSemitones, keyTarget, keyLockOn,  // key
bpmSource, tempoInterp, syncMode,      // tempo
crossfader, crossfaderCurve, cfSide,
insertParam, insertBypass,             // insert scope; index carried in payload
inputGain, inputMonitor, inputSource,  // input channels
instGain, instMidiChannel,
masterGain, limiterCeiling, masterKey,
channelFader, fullMixGain, pitchStem, filterStem, sendStem,
reverbMix, echoMix, deckPlay, deckSync, liveKeyOn,
beatOffset, downbeat, crossfaderReverse, masterBpm, hostSync, beatSync,
micMonitorGlobal, micGainGlobal, liveInstrumentOn, liveInstrumentGain,
masterFxX, masterFxY, smartMasterOn, smartMasterMode, smartMasterAmount,
stemLink, padGain, slipMode, padTrigger,
transitionFrom, transitionTo, transitionCurve,          // v4 perform dock
masterStemGain, masterStemMute, masterStemSolo,
chainMix, chainBypass, inputArmed, inputLowLatency,
inputCompThreshold, inputCompRatio, inputCompAttack, inputCompRelease,
padStop, musicalSceneQueue, musicalSceneCancel, channelCue, channelSend, sendReturn,
samplerRoot, performanceTransport, originalMixPlayback,
sessionClipLaunch, sessionClipStop, sessionClipRelease, // Session clip grid
keyMatchMode, masterKeyMinor,                           // Mode-aware key matching
stemTier,                                               // stem set a take played (2026-12-12)
clockPosition, clockShift,                              // the project clock on tempo link (2026-12-23)
```

**Session clip grid events.** They record launch *intent*, never the resulting seek,
so the audio thread re-derives the identical quantized fire on replay
(`StemDeckSessionClips` proves the replay is sample-identical).

| ParamId | Scope | `index` | `value` | `stableId` |
|---|---|---|---|---|
| `sessionClipLaunch` | channel | scene row | quantum beats (0 = immediate) | cell content hash; replay refuses a launch whose cell was edited |
| `sessionClipStop` | channel, or master = every channel | — | quantum beats | — |
| `sessionClipRelease` | channel | — | 1 | — |

The clip definitions themselves live in project state (`<SESSION_CLIPS>`), not in the
stream: a cell is a section of a track (start/length in that track's beats from its
downbeat), so the grid survives a track's beat-grid being corrected.

**Key matching events.** Ordinary APVTS-backed parameter writes (`KeyMatch.h` decides
the transpose from them; the audio thread and the UI call the same function).

| ParamId | Scope | `value` |
|---|---|---|
| `keyMatchMode` | channel | 0 off, 1 same key, 2 harmonic (cheapest compatible key, never > 2 st) |
| `masterKeyMinor` | master | project key mode: 0 major, 1 minor (pairs with `masterKey`, 0 = no project key) |

With `keyMatchMode` = 0 the legacy tonic-only `keyTarget` / `masterKey` behaviour is
unchanged bit for bit, so streams captured before these IDs existed replay as recorded.

**What a take starts on (2026-12-12).** At take start, and when a channel loads
mid-take, each loaded channel gets two events, in this order:

1. `trackLoad`, carrying the file's `contentHash` and its `analysisVersion` (§6.2).
   A stored analysis also carries the method that made it (`TrackAnalysis::kMethod`,
   `method` column, NULL = 1). A new load only takes a result from the current method;
   a pinned version is returned whatever its method. New results get the next free
   version and never replace a row.
   Replay pins that cached version (`pinDeckAnalysisVersion`), the BPM parameter
   included, whatever the cache has learned since. It is skipped when the channel holds
   other material (hash mismatch) or already plays that version.
2. `stemTier`, a param event appended to `ParamId`. It comes second because a load
   releases the tier pin.

| ParamId | Scope | `value` |
|---|---|---|
| `stemTier` | channel | 0 full set, 1 fast tier, 2 neural partial, 3 none (the live splitter) |

Replay pins 1 and 3 (`pinDeckStemTier`), so a take played on fast stems, or on no
stems, does not pick up stems cached since. What it does in each case:

- **0 and 2 apply nothing.** The cached full set plays. A take that started on
  neural-partial stems (only some windows separated) therefore replays on the full
  set, not exactly: the windows are not stored.
- **1 works whether or not the fast tier is switched on.** The pin installs fast-tier
  lanes and an offline render computes each window it reaches (`fillFastTierOffline`).
- **When the pin cannot be applied, replay plays what is there and counts a miss**
  (`getStemTierReplayMisses`). This happens when the event arrives on a realtime
  thread, because the pin allocates.

Both events are applied live too, where they are no-ops: the channel already plays
that version and tier.

Compatibility:
- **Old takes still replay.** A stream recorded before these events has none of them
  and replays as it always did. `StemDeckAnalysisHold` part F checks this: the take
  with its `stemTier` events removed is sample-identical.
- **Older builds cannot read new takes.** A build older than `stemTier` refuses a
  stream that contains it (`unknownEnumValue`), as with every appended ID.

**Clock events (tempo link, 2026-12-23).** While tempo link is on, the audio thread
corrects the project clock towards the beat it shares with other apps. Each correction is
an event at the block it was made in, so a replay plays the take with no link.

| ParamId | Scope | `index` | `value` |
|---|---|---|---|
| `clockPosition` | master | 1 = the clock runs even when nothing plays, 0 = only with something playing | the project beat this block starts on |
| `clockShift` | master | 0 = glide at 0.5% of the tempo, 1 = at 4% | beats to glide by, from this block |

`clockPosition` is written at take start (and at each rolling state copy) while linked,
when the link goes on or off, and when the clock is put in place in silence. If a glide
was under way, the part still to go follows it as a `clockShift`. The link's tempo is
not here: it arrives as ordinary `masterBpm` moves.

Takes made with tempo link off contain neither event. **One-way door:** a build from
before them refuses a stream that has one (`unknownEnumValue`), as with every appended ID.

**Tempo interpretation values (`tempoInterp`, channel scope).** `value` is the
choice index: 0 normal, 1 half-time, 2 double-time, 3 x1.5 (3:2), 4 x2/3 (2:3).
3 and 4 were appended on 2026-12-08 for detections read at 2/3 or 3/2 of the true
tempo (11 of 36 GiantSteps tracks were read at 2/3 before the DSP fix). From the
same date the interpretation also scales the Anchor and Groove warp grid (each
analysed beat advances that many project beats). Before, those modes ignored it.
Streams that never set `tempoInterp` replay bit for bit, and so do Strict-mode
streams. A stream captured earlier that set half/double time **in Anchor or
Groove mode** now replays with the correction applied, which is the behaviour it
asked for and did not get. Host automation recorded in a DAW for this
parameter stores 0-1, so it lands on different choices now that there are five.

Appending is safe. **Renumbering or reusing a value is a breaking change** and requires
a schema-version bump plus a migration.

---

## 5. Continuous controls — the endpoint rule

Coalesce to ~60 Hz **but always emit the first and last sample of a gesture.**

```
touch  -> Event{param, value=v0, gesture=begin}
drag   -> coalesced samples at <=60Hz, gesture=none
release-> Event{param, value=vN, gesture=end}     // ALWAYS emitted, never coalesced away
```

Dropping the endpoints is the subtle failure the brief warns about: the mix ends up
at a *nearby* value instead of the exact one the user released on, and replay diverges
slowly rather than obviously. `gesture=end` events are exempt from coalescing.

---

## 6. Determinism requirements (what A1's test actually checks)

For replay to be sample-identical, all of the following must hold. Each is a real
constraint on the engine, not just the schema:

1. **No wall-clock, no `Random`, no uninitialised state** anywhere in the render path.
2. **Analysis is pinned, not recomputed.** A replay must use the *same* beat grid and
   key as the live pass. Since neural refinement lands asynchronously (§A3), the
   analysis actually used must be recorded — proposal: `trackLoad` carries the
   `contentHash` **and** an `analysisVersion`, and the refined analysis is written to
   the session so replay loads it rather than re-running the models. *Without this,
   A1 cannot pass — background refinement is inherently non-deterministic in timing.*
3. **Fixed block size for render.** Replay renders at a declared block size; results
   are only guaranteed identical at the same block size, because IIR filter state
   evolves per-block.
4. **Denormal handling identical** (FTZ/DAZ set the same in both passes).
5. **Channel order canonical.** Replay iterates channels in id order, not creation or
   list order.

> **RESOLVED (Q4, 2026-07-27): no cross-block-size determinism.** The hash test fixes
> a block size and identity is only guaranteed at that size. Requiring identity across
> block sizes would permanently forbid per-block-dependent DSP; the cost was judged not
> worth it. A replay must therefore record the block size it was captured at and refuse
> to verify against a different one rather than silently comparing.

**A move of the beat grid brings its grid with it (2026-12-23).** The channel's tempo,
nudge, downbeat, tempo reading and sync mode shape a grid that the message thread builds.
A live move published it from the message loop; a replayed move never did, so until this
date a replay ignored all five during a take. `writeParamFromEvent` now publishes the grid
before a block may play the move, live and in replay. Old streams need no flag: their
replays now follow what their takes sounded like (`StemDeckOldTakes`: sample for sample
for streams from 6de08af on, within the one block described below for older ones;
`StemDeckGridMoves` checks today's takes). Moved by a DAW on its audio thread, these five wait
during a take: blocks keep the old value until the message thread has built the grid and
logged the move, then play both in the block it is stamped with (`gridMoveWaiting`,
`gridAccepted`). Values that a ramp passes between two turns of the message loop are not
in the take, and were not heard.

**Where a move is stamped (2026-12-13).** The rule replay uses is: an event whose
`atSample` falls in block b is applied before block b renders. Live capture now stamps
every event at the start of the first block that actually played it.

- **What was wrong, and since when.** From the first production clock (the
  `setClockSamples` caller in `processBlock`) until 2026-12-13, a UI move was stamped
  with the start of the block in progress or just finished. The audio thread had
  already read its state for that block, so the move first sounded one block later.
  The replay played it one block early (11.6 ms at 512 / 44.1 kHz). A move that landed
  while a block rendered was worse: the channel picked it up part-way through that
  block or in the next, depending on when it read it. No stamp could match that.
- **The fix.**
  - The audio thread copies every parameter once at the start of each block, and
    reads inside the block come from that copy.
  - A UI move is applied inside a seqlock. A copy that overlaps a half-done move is
    retried, or the block keeps the previous copy.
  - Each block records which UI writes its copy holds. A UI event's `atSample` is
    resolved to the start of the first block that held it.
  - State outside the parameters is not applied by the UI during a take. It waits in a
    queue, and the audio thread applies it at the start of a block. This covers channel
    mute and solo, cue, send and return, crossfader side, the input, instrument and
    sampler settings, deck seek, beat jump and loops, loop roll, slip, original-mix
    playback, project transport, pads, and a chain's mix and bypass.
  - Every UI move, of either kind, has one running number. A block plays exactly the
    moves up to its number, so "seek, then Play" cannot be split over two blocks.
  - With no audio running (no block for 200 ms) there is no block to wait for, so a
    non-parameter move applies at once.
  - A host on the message thread, a JUCE attachment and mapped MIDI write a parameter
    before the dispatcher hears of it. During a take the block copy keeps such a value
    back until its event is announced (microseconds later), for at most 8 blocks.
  - Events dispatched inside a block keep the block's exact sample. Host automation
    that arrives between blocks is stamped at the next block whose copy holds it.
- **Old streams are untouched.** A take written with the new clock sets
  `kFlagSoundingClock` (bit 0 of the header's `reserved` field, appended; older
  builds wrote 0 there). Replay reads every stream the same way. An old stream
  still replays exactly as it did before, one block early included; it is not
  re-timed.
- **How a synced track starts (2026-12-17).** `kFlagLandsOnGrid` (bit 1 of `reserved`)
  says the take was played with the rule that Play puts the track's beats on the
  project's beats, at most half a beat from its cue. Streams without it kept whatever
  phase Play fell at, held the distance in samples, and spaced the beat map by the tempo
  knob. A replay must call `MainPluginProcessor::adoptStreamRules (header)` before the
  first event; the old rule is kept in the code for that. A take also writes the flag
  for the rule it ran under, so replaying an old take and recording it again stays
  marked as old.
- **How Groove follows (2026-12-17).** `kFlagGrooveFollows` (bit 2) says Groove followed
  the song's tempo over about 16 beats. Without it Groove held the average tempo and
  drifted on songs that speed up or slow down. Same `adoptStreamRules` call. Fixtures
  `old-takes` (no flags) and `old-takes-6de08af` (bit 1 only) hold both older rules.
- **Capture never waits on the audio thread.** (Host automation there still builds
  a few strings to look the parameter up; that is older and not fixed here.) Events from the audio thread or any
  other worker go into a preallocated lock-free queue (16384 events). The message
  thread moves them into the take about 30 times a second, and whenever the take is
  read. A full queue counts a drop. The drop count is in the editor's recording
  health, the phone's master note, the workflow report and the take's arrangement
  file (`droppedControlEvents`).
- **Inserts, session clips and mid-take loads stamp where heard (2026-12-17).**
  - Hosted plug-in parameters and per-insert bypass. The message thread finds the
    parameter (strings, the chain's lock) and hands the audio thread a resolved move:
    insert, parameter index and the chain's structure number. At its block start the
    move is queued on that chain (64 slots), and `HostGraph::processChain` applies it
    under the chain lock before the inserts run, with `setValue` (no listeners). If
    the chain was edited in between (structure changed) or the queue is full, the move
    is dropped; a missed chain lock holds it for the next block and counts it late.
    `getInsertMovesNotExact()` sums both. With no audio running it applies at once, as
    before. Sandboxed inserts are not latched (left for the sandbox merge).
  - Session clip launches, stops and releases. The launch is built on the message
    thread (`makeSessionLaunch`; it reads the clip grid, not the playhead) and queued to
    the launcher at the block start, so the launcher quantises it in the block it is
    stamped at.
  - A track loaded into a channel during a take. Its audio is published inside the
    host's callback lock, together with a `trackLoad` event of analysis version 0
    ("audio published, analysis to follow"), so the event's stamp is the first block
    that plays the new audio. Its analysis is applied the same way with the versioned
    `trackLoad` and `stemTier`. Replay ignores version 0 (`applyTrackLoadEvent` pins
    versions only), so older readers are not affected. This relies on the host holding
    its callback lock around `processBlock`, which JUCE's players and plug-in wrappers do.
  - Adding or removing a channel is refused during a take (`addChannel` returns -1,
    `removeChannel` false), so it cannot sound early.
- **Still not covered:**
  - Musical scene launches. Their queue reads a shared pointer that the audio thread
    may not touch, so they are queued from the message thread. They start on a beat,
    so it matters only when that beat falls in the same block.
  - Moves made inside a plug-in's own editor reach the take when the editor timer
    polls them, a few tens of ms late.
  - Sandboxed inserts.

---

## 7. Storage

- Binary, little-endian, fixed-size records (the union is fixed-width) so the stream is
  seekable and memory-mappable.
- Header: `magic "SDEV"`, `schemaVersion`, `sampleRate`, `createdUtc`, `blockSize`.
- **`schemaVersion` is checked on load. A newer version is refused, not guessed at.**
- The session holds **both** this event stream and recorded-audio assets (live input
  is captured audio; its fader/FX moves are still events — §A1/§A4).

---

## 8. What this obsoletes / touches

| Area | Impact |
|---|---|
| `PerformanceEvent` / `PerformanceRecorder` | Stays as the human-readable export; no longer the source of truth |
| `SessionModel` (beats, `kSchemaVersion=2`) | Superseded for capture; `TrackRef` pool concept carries over |
| ~40 control call sites | All must dispatch instead of mutating APVTS directly |
| Rendering | Must read resulting session state, not APVTS |

---

## 9. Implementation record

The originally estimated **3–5 weeks** of architecture work is now represented by
`EventStream`, `EventDispatcher`, the versioned `AnalysisCache`, complete ParamId
ownership, and `StemDeckReplayHash`. The remaining work is coverage rather than
schema construction: dense gestures, long performances, real hosted plugins, live
inputs, and structural edits must be added to the hash matrix before release.


---

## 10. What is safe to change now that this is agreed

**Safe:** appending to `EventType` or `ParamId`; adding a payload struct; adding fields
to the header. All are backward-compatible reads.

**Breaking — needs a `schemaVersion` bump and a migration:** renumbering or reusing any
enum value; changing a payload field's type or meaning; changing `(atSample, seq)`
ordering semantics; changing what `Scope` addresses.

**Not covered by a version bump:** the decisions in §0. Reversing Q1 (intent vs audio)
or Q2 (id vs index) is not a migration, it is a rewrite of both halves.

---

## 11. Implementation phases and current status

Sequenced so each lands something verifiable. Honest total: **3-5 weeks**, and the
schema itself is only the first few days.

1. **Types + storage — COMPLETE** — the structs, the binary reader/writer, `schemaVersion` refusal
   on load. Verifiable with a round-trip test, no engine changes.
2. **Analysis pinning (§6.2) — COMPLETE** — `contentHash` + `analysisVersion` on `trackLoad`, and
   persist the refined analysis into the session. Do this EARLY: it is the item most
   likely to invalidate assumptions, and the hardest to retrofit.
3. **Dispatch inversion — COMPLETE FOR 58/58 PARAM IDS** — control call sites emit
   events instead. The bulk of the work. Incremental: one control group at a time, with
   the old path removed as each lands.
4. **Render-state authority — ACCEPTED VIA THE SINGLE APPLIER** — `applyEvent()` is
   the only mutation authority for live and replay; APVTS remains the lock-free host
   automation/state mirror read by DSP. Replacing that mirror with a duplicate state
   store would add divergence risk without changing the proven replay result.
5. **Replay + hash harness — COMPLETE FOR THE CURRENT MATRIX** — the A1 gate renders a captured session twice at a
   fixed block size and compare sample-exactly.

Determinism prerequisites (§6.1-6.5) are constraints on 3-5, not a separate phase:
no wall-clock, no `Random`, no uninitialised state, FTZ/DAZ identical, channels
iterated in id order.
