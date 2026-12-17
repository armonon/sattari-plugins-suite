# Exact replay of captured moves: hand-over, 2026-12-17

Nothing is committed. All of it is in the working tree of `codex/iphone-studio`.
The rules and limits are in `docs/event-stream-schema.md` section 6; this note is
where the code is and what state it is in.

## What changed
- `EventDispatcher.h`: lock-free capture queue for the audio thread; one running number
  per UI move; a record of which moves each block played; `toAudio`, the queue of
  non-parameter moves; `alreadyApplied` for moves reported by a parameter listener.
- `MainPluginProcessor.cpp`: `captureParamSnapshot` (copy, hold, then the queued moves),
  `readParam`, `announceParam`. Nothing inside a block may read a parameter with
  `->load()`; use `readParam`, `getFloatParam` or `getBoolParam`.
- `MainPluginProcessor_Events.cpp`: `writeParamFromEvent` (the one parameter write),
  `applyDeckTransport`, `prepareBlockEvent` (message thread), `applyBlockEvent` (audio
  thread), `applyChannelState` (shared by both paths).
- `DeckPlayer::beginLoopRoll` takes the source rate. That file now belongs to the
  timing session.
- `Header::reserved`: bit 0 is `kFlagSoundingClock`. Bit 1 was offered to the timing
  session for its new phase rule.
- `LiveLoudnessMeter.h`: the meter thread is asked to stop and waited for, not killed.

## Adding a captured move
A new parameter needs nothing extra. New state outside the parameters: add its id to
`prepareBlockEvent` and its store to `applyChannelState`. The store must not lock,
allocate or look up shared ownership.

## Test
`StemDeckAnalysisHold` (generated click/tone track): H is the clock, J the 60 s stress
take, G and I closing down. After changing a header others include, rebuild every target
that uses it: a binary made half from old and half from new headers corrupts memory.

## State on 2026-12-17
- Contract suite at -j2: 80 of 81 passed. `StemDeckAutoStemLoad` failed; the separation
  session has since fixed it (passes in `build/stemdeck-133`). The full suite has not been
  rerun since; the parent session will run it on everyone's finished code.
- `StemDeckIntentClock` was changed: it still expected the old stamp, one block early.
- `StemDeckMasterAlignment` was changed: it outran the disk, so the recorders dropped
  blocks. It now records in offline mode and checks that nothing was dropped.
- Not done: the app has no screen that replays a stream. Host automation on the audio
  thread still builds strings to look its parameter up.
