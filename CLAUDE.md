# StemDeck — Master Project Brief

**Owner:** Armon Nasiri / Sattari Audio
**Status:** pre-1.0. Neural stack partially built; capture/arrange layer not yet started.
**Stack:** C++ / JUCE 8, ONNX Runtime, SQLite. Targets macOS and Windows.
**Repo:** github.com/armonon/sattari-plugins-suite — work on branch `unified`, in `~/Projects/StemDeck`.

---

## 1. What this product is

StemDeck is **a DJ performance surface married to a DAW arrangement editor**, for producing **studio mixes**, not playing live gigs.

1. Perform a mix on decks, by hand.
2. Everything is captured as editable intent, not as a recording.
3. Refine it in an arrangement view like a DAW.
4. Export at higher quality than what was performed.

**One-liner:** *Perform your mix, then produce it.*

**Target user:** mix-series producers, radio-show DJs, podcast/label mix commissions — anyone selling or publishing mixes.

### What StemDeck is NOT (explicitly deprioritized — studio-first)
- Live gig features: multi-channel cue out, HID/CDJ integration, booth-readable UI, panic recovery
- Slip / censor / loop-roll — live reflexes; edit afterward instead
- Broadcast / Icecast / RTMP streaming out
- Streaming service integration (Beatport/Tidal/SoundCloud) — studio mixes come from owned files

MIDI controller support IS wanted (basic learn-mode map is enough). No HID.

---

## 2. Non-negotiable architecture: capture intent, not audio

**Everything depends on this and it cannot be retrofitted.** Do NOT record the master. Record a **timestamped event stream against the master clock**: deck loads (identity, grid, content hash), transport events, every parameter change, per-deck tempo/pitch state, insert-plugin params on every stem lane.

The arrangement view is a **rendering of this stream**. Audio is rendered only at export.

| Feature | Needs the event stream because |
|---|---|
| Transitions as editable objects | The transition is a region of events, retimeable as a unit |
| Retroactive mixing | Source audio + separation still exist; the cut was a decision, not a destruction |
| Tempo re-export | Every event re-times against a new master tempo |
| Non-realtime render quality | Export re-renders from intent at full quality |

**Design the session file schema and capture event format before building anything downstream.**

---

## 3. Headline features

**Tier 1 (the demo):** transitions as editable objects; retroactive mixing (drag a stem lane's end to run a vocal longer); export at a different tempo than performed; stem-colored waveforms with intro/build/drop markers.

**Tier 2:** non-realtime render quality; comping transitions; stem freeze; cross-deck stem routing; overdub passes.

**Tier 3:** transition scoring *with explanation*; automatic first-pass mix; practice scoring (hold — different product).

**90-second demo, no narration:** perform a rough transition → drag it later → extend the outgoing vocal past the cut → change master tempo 124→128, everything re-times → export → the render is cleaner than the performance.

---

## 4. Instant load (architectural, not an optimization)

Three full-track analyses can't be made fast — make them non-blocking.
- **Playable in one buffer** (~2 s decode). Waveform, grid, key, stems arrive later.
- **Persistent analysis cache — do this first.** SQLite keyed by content hash: grid, key, energy, structure, peaks. Most loads are re-loads → instant for least work.
- **Progressive disclosure, visibly** — coarse then refine; DSP grid then neural snap.
- **Background pre-analysis** (idle; prioritize visible→crate→rest; pause during transport).
- **Speculative separation** on hover/queue.
- **Memory-mapped audio**; decode-on-demand for compressed formats.

**Order:** cache → progressive UI → speculative separation.

---

## 5. UI/UX — simple but a true powerhouse (depth on demand)
- One primary surface at a time (Perform vs Arrange are different screens).
- Progressive disclosure; direct manipulation over parameter lists; show state not modes.
- Fluidity is frame timing: GPU waveforms, 60fps floor, 150–250ms interruptible transitions, no UI-thread blocking ever, optimistic UI.
- Visual language djay is beatable on: stem-colored waveforms, structure markers, transitions as visible objects, the Blocks look (white ground, ink type, one flat colour per stem, a black action bar; chosen by the owner 2026-12-09, replacing the earlier dark direction), typography as hierarchy (BPM/key large, rest recedes).

**How layout is enforced.** `plugins/stemdeck/src/LayoutStack.h` is a constraint
solver: rows and columns declare `min` / `preferred` / `grow` / `priority`, and it
shrinks lowest-priority-first and sheds whole items rather than ever overlapping
them. It exists because hand-rolled `removeFromX(<literal>)` chains silently
produced overlapping header controls and starved the stem waveform to a sliver at
1280x800. Verify layout changes with `StemDeckEditorRender` **at 1280x800**, not
just at 1680x1050 — the narrow case is where it breaks.

**Surfaces.** PERFORM opens on the Blocks board (`BlocksPerformView`): one row per
channel, one block per stem, tap to switch a stem. Each channel shows its tempo,
key and place in the bar, and the crossfader sits in the bottom bar with its two
ends choosable. "More" opens the channel page (`BlocksChannelView`: stem levels,
EQ, filter, cues, loops, sync); "All tools" there opens
`BlocksTrackToolsView` (effects and pitch per stem, timing, bar jumps, hold to
repeat, loop points, stems and MIDI). The header's Tools button opens
`BlocksToolsView` (project, timing, microphone, MIDI, and the effects rack), and
the master level opens `BlocksMasterView`. "More" on an audio input or MIDI
instrument channel opens `BlocksSourceView` (level, EQ, filter, and for inputs
echo, reverb, squash, source, hear, record, low latency). Every control on it goes
through the dispatched setters; the older `ChannelStrip` set an input's EQ and
filter on the body directly, so takes never saw those moves. The mixer (`MixerView`) reads the same model as the
board, so the two cannot disagree. ARRANGE opens on Blocks too (`BlocksArrangeView`): one row per stem, the
performed handovers as slants, and a bar of plain actions (8 bars longer, fade the
end, give to B now). "All tracks" opens the full timeline. Both edit the same clips.

**Stem prints.** A take becomes stem rows because `StemPrint` re-drives each channel
from a per-block log of what it was told (`DriveLog`) and writes clean per-stem
FLACs beside the take. Switched-off stems are printed too, which is what makes
"run the vocal 8 bars longer" possible after the fact. The files are a rendering,
not the source of truth. The stem filter, echo and pitch are in them. They cost disk space.

**Stem prints and export, 2026-12-17.** A hosted plug-in whose latency changes after
load (a setting) used to leave its stem early until the graph was rebuilt:
`HostGraph::followLatencyChanges` now rebuilds it, and holds the change until a take
stops (print matches the take at -110.5 dB across a 116 -> 186 move). Stem switches in
Arrange now glide over the same 30 ms as live, from the switch (was a 3 ms fade ending at
it; the prints export was -25.5 dB against live at a switch). **Export at a new tempo
re-drives from the source** (`MainPluginEditor_Redrive.cpp`): one stretch at the export
tempo, the channel's summed stems where no stem was edited, per stem where one was. Before,
it stretched the prints again (a second stretch). 128 against 124, FMAK 123563 -> 115680:
level -0.45 dB -> +0.10 dB; GiantSteps 4565270 -> 633082: -0.65 -> -0.03 dB. Per-stem
prints under key lock stay about 0.5 dB under the channel (stretching each stem alone loses
shared content); that is a known limit of prints, not of the export.

**2026-12-18.**
- **Earlier versions no longer hangs.** A non-ASCII bullet in a `Time::formatted`
  pattern made `wcsftime` fail, and JUCE grew its buffer forever (100% CPU, never
  returns). `SessionHistoryPanel` now formats ASCII only and joins the bullet after.
  `StemDeckWorkflowPanels` fails on the old format (its watchdog) and passes on the
  fix. Never put non-ASCII in a `Time::formatted` pattern.
- **Bar lines on the wave page come from `getDeckBarGrid`'s count** (phone and desktop,
  `WaveformDisplay::setBeatGrid`), the same count Line up and the board use. With no
  count, the old every-4th-line rule stands.
- **`StemDeckDemoCheck` grades only what it can measure.** Drums are graded on the same
  window at both tempos; a song with no grid reference, a near-silent vocal, or a fade
  with no vocal before it prints NOT GRADED, never a pass. On three FMAK pairs, the
  graded checks all passed, apart from two sync checks that are still open (A's 177 BPM
  sync in the take, A's prints keeping hits).
- **The export mixdown read a clip that starts between samples half a sample off**
  (until 2026-12-18, 61e2cad; `ArrangementMixdownJob` rounded the clip start but read
  the source from the unrounded position). `StemDeckMixdownAlignment`, generated noise:
  -3.6 / -2.0 dB left over before, -300 dB after. It was not the cause of the export
  against live difference; the next item was.
- **Channel take files are float (2026-12-19, 04ab0dd).** A channel's recordings before
  and after its fader (`take-deck-X-source.wav`, `take-deck-X.wav`) were 24-bit WAV, which
  clips at full scale. A channel can run over 0 dBFS before the master limiter, so the
  file held a clipped channel; the export from intent played it, came out quieter than
  live, and its limiter never acted. Now they are 32-bit float (`MasterRecorder` float
  option); the master take stays 24-bit (after the limiter). Takes recorded before keep
  their clipped files. `StemDeckHotChannelTake` (generated, channel at +8.6 dBFS before a
  0.2 fader, limiter idle): recording peak 0.00 -> +8.63 dBFS, master against recording x
  fader -10.3 dB (FAIL) -> -128.7 dB. FMAK 112315 -> 112369, export against live master,
  full level: A alone -37.3 -> -148.4 dB, blend -30.0 -> -66.4, B alone 0.22 dB / -27.8 dB
  FAIL -> 0.00 dB / -140.6 dB, whole take -30.1 -> -71.5; loudness identical (-11.65 LUFS,
  -1.03 dBTP), lag 0. All three FMAK pairs, full demo on the fixed build: export against
  live master A alone -148 to -200 dB left over, B alone -141 to -156, whole take -71 to
  -72 (the prints in the blend, about -66, are not graded); loudness equal on every pair;
  123563 -> 115680 passes the whole demo check; the vocal 8 bars longer and the 128 BPM
  re-driven export pass where graded.  Old 24-bit takes
  still open and export (stand-in: a float take converted to 24-bit, -126.5 dB against
  the original export). Float makes those two files a third larger.

**The owner's flow, end to end (2026-12-19, merge 8eb4a1e).** `StemDeckUserFlow`
(manual; needs the FMAK songs, skips with 77 without them) drives the real processor and
editor through the buttons a user presses: two songs in, Line up and **Match key**, record,
A's drums off live, Arrange, move a block, **Split here** twice and **Delete**, **Delete
row** (vocals), bass row **-6 dB** and **-2 st**, export. FMAK 123563 + 115680, one run:
63 of 63 checks; contract suite 102 of 102. Figures: one Line up press from six starting
places; A's drums gone after the switch (-240 dB); the cut silent, the music around it
unchanged (0.00 dB); bass -6.00 dB and -200.0 cents; edited mix -13.98 LUFS, -1.03 dBTP;
kicks 13.5 ms apart in the export.
- **First song sets the tempo** (through the captured `masterBpm`, rounded to 0.01;
  follows the neural tempo if it lands before anything plays; left alone once the user
  sets a tempo, a second song loads, anything plays or a take exists). In the processor
  since 2026-12-19 (c88343b): `noteUserSongLoad` from the desktop and phone load paths;
  replays, restores and tests that load directly keep their tempo. `StemDeckAnalysisHold`
  checks it. The phone calls are compiled syntax-only, not run.
- **Demo check sync (2026-12-19, 4f4c9c5):** a channel that Strict plays straight because
  its beat is uneven, or whose hits match under 0.5, is NOT GRADED. Both old FAILs were
  these (121213 B: a steady 354.5 ms against the all-beats phase; 112315 A: 0 +/-2 ms at
  match 0.35-0.43). All three FMAK pairs now print DEMO_CHECK_OK.
- **Row pitch is re-rendered from the source** (`MainPluginEditor_RowPitch.cpp`): the
  drive log re-driven with the semitones added; a stem rendered alone goes through Rubber
  Band (`DeckPlayer::setStemAloneRender`). `StemDeckStemPitch`: within 0.01 cents on
  generated tones.
- **Live per-stem pitch through Rubber Band (2a0698a).** As soon as one stem was pitched,
  the whole channel went through the granular key lock, which left a 110 Hz bass 41-300
  cents off and the unpitched stems beside it up to 50 cents off. Now one or two pitched
  stems each get their own preallocated Rubber Band stretcher (`DeckPlayer::
  setCoherentStemPitch`), read from the same cursor at the same tempo, primed and trimmed
  alike, summed before EQ, filter and fader; no audio-thread allocation, no added latency.
  `StemDeckStemPitch` (generated tones): bass and the music beside it within 0.1 / 0.01
  cents, pitched-stem clicks 0.16 / 0.57 ms from the lock (bound 2 ms); its `granular` mode
  fails on the old path. **Stream flag `kFlagCoherentStemPitch` (0x0008):** takes without
  it replay pitched stems through the granular path, as recorded (OldTakes, both sets,
  pass); a build from before ignores it and plays a new take's pitched stems granular.
  Still granular live: three or four stems pitched at once, or a channel with a stem
  filter, stem echo send or stem plug-in on. CPU of the extra stretchers not measured.
- **The phone plays a pitched row's render** (cf1a6e7); without the render on the device it
  plays the print, unpitched.
- **One-way door, accepted: arrangement schema 5.** A pitched row saves `pitchSt` and its
  blocks name the render as `file` and the print as `printFile`. A file with no pitched row
  is still written as 4, byte for byte. A build from before 5 plays the pitched renders
  but does not know the row's pitch. `StemDeckArrangementEditing` checks 4 and 5 both ways.
- **Line up's flaky first press** was the bar-count problem fixed in 158f663. The "B 69.5
  ms off" export failure was the check (all drum onsets folded against whole-mix onsets),
  not the prints: the export holds each print at 0.0 ms, and each print sits 0-1 ms from
  live in a typical bar. Known limit: a drums-only print against a whole-channel recording
  picks another onset in fills and Line up bars (14-295 ms in a few bars), so the typical
  bar is graded and every bar listed.
- No listening test, and not yet hand-run in the installed app.
  `docs/notes/stemdeck/USER_FLOW_2026-12-17.md`.

**2026-12-22, found by performing in the installed app.**
- **A reopened project played every song off tempo** (since 2026-12-17, when a reopened
  project began to keep its saved tempo). The beat grid the audio thread plays on was only
  rebuilt by a tempo change, so after a reopen the channel kept the empty 120 BPM grid: at
  a 128 project a 125 BPM song ran at 128/120, and Line up could not hold. The load now
  publishes the grid, and `TrackDeckBody::takeGridWanted` lets the processor's 30 Hz timer
  republish for any channel rendering on a grid that is not its song's.
  `StemDeckAnalysisHold --reopen` checks the speed after a reopen. Takes recorded from a
  reopened project before this were really played at that wrong speed. **Every other test
  loaded its songs fresh, which is why none saw it: test through a reopen as well.**
- **Replays ignored beat-grid moves (found and fixed 2026-12-23).** A channel tempo, nudge,
  downbeat, half/double time or sync mode change made during a take was heard live but not
  in the replay. The old-take references hid it, because they were the old code's own
  replays. Now the grid is published with the move (`publishDeckGrid`). Proven against the
  live passes of the two builds that recorded the fixtures, and by `StemDeckGridMoves`
  (generated click track). Arrange, prints and exports never used that replay path.
- **Runs on this code (2026-12-23):** contract suite 103 of 103; `StemDeckUserFlow` on FMAK
  123563 + 115680 OK; `StemDeckAnalysisHold` 5 of 5. Name the test targets when building:
  `all` does not rebuild them, and an overnight run on 12-22 passed on stale binaries.
- **Later on 2026-12-23.**
  - A channel's tempo, nudge, downbeat, tempo reading or sync mode automated by a DAW now
    sounds in the block it is stamped with (`StemDeckGridMoves`, generated click track, a
    ramp on every block, two controls at once).
  - Arrange draws a whole channel at the level it plays; one that was never heard (the
    crossfader away from it all take) is flat and says "not heard in this take". Such a
    channel gets no stem rows: there is nothing to split.
  - A closed crossfader end logged the same level on every block (about 5,600 entries a
    minute); it is logged once now.
  - Every desktop menu goes through `stemdeck::inBlocksLook`. Without it JUCE draws its
    own dark menu. `MENU_PICS=<folder>` on the blocks-arrange render photographs them.
  - **Load of pitched stems** (`StemDeckStemPitch load`, generated tones, this Mac, one
    channel, share of a 512-sample block at 44.1 kHz): key lock 4.6%, one stem pitched
    8.6%, two 12.9%. **Known limit:** the one block where the stretchers start costs far
    more: 31%, 63% and 87% there, and over 100% at a 128-sample buffer (155% for key lock
    alone, over 300% pitched), so a small buffer can click at that moment.
  - **Runs on this code:** `StemDeckUserFlow` (FMAK 123563 + 115680) OK, `StemDeckAnalysisHold`
    5 of 5. Contract suite 100 of 103 on a very busy Mac, three timeouts; two passed on a
    rerun. The third, `StemDeckAnalysisHold`, timed out again at load 80 with one failed check:
    closing during the neural pass took 16.5 s (bound 15 s; 0.52-0.60 s in the five runs).
    Closing waits for the inference step in progress.
- **Universal release dry run passed (2026-12-23, b6bb3fe):** 103 of 103, soak, Core ML gate
  on one FMAK song, AU check and pluginval 10 on both CPU halves (Intel under Rosetta).
  Unsigned. No DAW, clean Mac or listening test. `docs/release/BEFORE-RELEASE.md`.
- **The app opens the set you left (2026-12-23).** An edited set lived only in the recovery
  autosave, which the next launch offered in a pop-up menu. Any click beside the menu
  dismissed it, and the next autosave wrote an empty Arrange over the set (seen in the
  installed app: a recorded and edited set was lost). Now the app reopens it without
  asking, saves on quit (`saveSessionOnQuit`), and autosaves every 15 s by the clock (it was
  75 s when idle). It asks only when the last reopen never finished, and a set that is not
  opened goes to Earlier versions. The plug-in still asks, and keeps its own file. Test
  editors (no wrapper) never write either file. Checked by hand: record, delete the
  vocals, quit, reopen. `StemDeckArrangementEditing` checks the state round trip.
- **Row pitch by arrow keys waits 0.5 s for the next press.** The first press started the
  render, which locked the box, so two quick presses gave one semitone.
- **Play All starts only channels with a song.** It set Play on all 8, so an empty channel
  got silent stem rows in Arrange, and a song dropped on it later would start by itself.
  A channel with no song gets no rows even with Play on (`regionsFor`).
- **Songs load while neural passes run** (4587a94): `refinePool` (1 worker) beside
  `loadPool` (2). They shared the pool, so a third song waited for the models.
- **A stem print that fails says why** and retries once (not with a hosted chain). Prints
  run at low priority while anything plays or records, and faster when idle.
- **Long-mix memory (`StemDeckSoak`, 30 FMAK songs, 541cfb0):** live memory is flat,
  344.6-348.5 MB over 5 cycles. The earlier "growth" was the measure (freed pages the
  system had not taken back). Peak while separating was 5.4-6.1 GB.
- A row's name in Arrange opens its menu (it used to silence the row). Record writes into
  the project folder with no save sheet, and the header's Stop Rec stops the take.

**Plug-ins hosted on a stem are in the prints too (2026-12-11).** At take start
`HostGraph::capturePrintChain` saves each stem chain (each insert's state, bypass,
chain mix). Insert moves applied during the take (`insertParam`, `insertBypass`,
`chainMix`, `chainBypass`) are logged at the take sample. After the take, each print
gets its own fresh copy of the chain (`stemprint::InsertChain`, wired and mixed like
`HostGraph::processChain`), replays the moves at those samples, and drops the chain's
latency so the print stays on the take's grid. `StemDeckStemPrint`, generated tones,
whole take, against the channel recording at the best lag and level:

| Insert on the vocal stem | left over | lag | a dry print would leave |
|---|---|---|---|
| built-in test insert (state, smoothed gain, filter, echo tail, 96-sample latency; param move, bypass, half mix in the take) | **-101.5 dB** | 96 = its latency | -8.5 dB |
| Morph EQ (Minimal Audio's VST3, `com.Minimal.morph_eq`, installed on this Mac; not a Sattari plug-in; param move, bypass, half mix) | **-110.2 dB** | its reported latency (49 in one run, 31 in another) | -8.8 to -11.9 dB |

The channel recording carries the chain latency and the print does not, which is
how it should be. The Morph EQ case runs only where that plug-in is installed. CI
has the built-in insert alone. **Still printed dry, and named per stem in Arrange
(`Channel::pluginsLeftOut`):** inserts in the sandbox helper (its real-time ring
falls back to dry when it runs late, so a print through it would not repeat exactly), plug-ins that are
quarantined or will not open, and a chain edited mid-take (inserts added, removed or
reordered). Limits: a move made in a plug-in's own editor reaches the log when the
editor timer polls it, so a few tens of ms late. A tail already ringing at take start
is not in the print. **The load crash marker is per process now (2026-12-12).** It was one
shared `load_pedal.txt`, so a second process starting while another opened a plug-in
(the app beside the plug-in in a DAW, or two tests under `ctest -j2`) read the load as
a crash and quarantined that plug-in for good; Morph EQ was quarantined that way
during a contract run. Now each process writes `load_pedal-<pid>.txt` and a marker only
counts while its process is gone. A pid reused after a reboot can hide one real crash.
The quick-split (no separated stems) path feeds the chain a stem
that already has the channel level on it, so a compressor there can act
differently; not measured.

**Chain mix and chain bypass keep the stems aligned (fixed 2026-12-12).** Until then
`HostGraph::processChain` blended the wet signal with an UNdelayed dry copy when the
chain mix was below 1, so a latency insert comb filtered. A bypassed chain also returned
its input undelayed while the stem compensation still counted its latency, so that stem
played early against the others. Now the dry copy goes through a delay line
(`HostGraph::DryDelay`, at least 16384 samples, sized on the message thread, so nothing is
allocated on the audio thread) set to the chain's latency. A bypassed chain keeps
running and outputs that delayed dry signal: its latency, internal state and tails
carry on, and un-bypassing does not jump. A faulted chain plays the delayed dry signal too.
The print's chain (`stemprint::InsertChain`) uses the same `DryDelay` and the same
order of steps. `StemDeckStemPrint` (`dryPathAlignment`, generated test signal, a
300-sample pure-delay insert, moves to half mix, bypass, un-bypass, bypass at half mix
and quarter mix): live output against the input delayed by 300 samples is -334 dB at
half mix and -336 dB through the bypass toggles, i.e. float rounding. The reported latency does not
change while bypassed. The print's chain equals the live one bit for bit.

**Bypassing one insert and a missed lock keep it aligned too (2026-12-13).** Bypassing
ONE insert used to be up to the plug-in: JUCE's default bypass does not delay, so an
insert that reports latency but does not delay in bypass shifted that stem. Now every
insert is followed by a `HostGraph::BypassTap` node: the insert keeps running, and the
tap picks the insert's output or the graph's latency-compensated copy of its input
(ramped over one block). The graph's latency stays the same. On a missed chain lock
the audio thread used to play one block of UNdelayed dry signal. Now it plays the
delayed dry signal (`DryDelay::processUnlocked`), and goes on playing it for the
chain's latency afterwards, because the inserts never saw the missed block, so their
output there is from before the gap. Then a 64-sample fade back.
`HostGraph::getChainLockMisses` counts the missed blocks. Same test, same generated
signal: insert bypass on/off -329 dB, the missed block after its fade -318 dB, the
latency after it -316 dB (was +5.6 dB: the stale insert output). The print never
misses a lock, so a take with a miss differs from its print in that block and the
latency after it. A bypassed chain or insert now costs the same CPU as a running one.

**Whole-channel lanes** (a channel with no stems) are recorded before the fader,
so Arrange rebuilds the level: the channel fader plus a per-block `send` event
(mute x solo x crossfader) logged during the take. Until 2026-12-11 Arrange
ignored the crossfader, mute and solo, and stored the linear fader in gain-knob
units (0.5 = unity), so those lanes played 8-14 dB hot. `StemDeckChannelArrange`
fails on the old code. Takes recorded before the fix have no `send` lane: the
fader is now read correctly for them, the crossfader still is not.

The arrangement used to be a
footer on the perform screen — the product's central claim rendered at the
smallest size on screen, competing for vertical space with the thing it was
meant to support. It owns its own surface now, and the perform screen gave the
reclaimed height to the channels.

**Every screen reviewed toward 10 (songboard-uxreview, merged 2026-12-19).** Per-screen
grades, before and after, are in `docs/notes/stemdeck/uxreview-phase2.md`; most screens now
sit at 9.5, none below 9. Rules it set:
- **Switches show their state.** A `BlockButton` that is an on/off setting calls
  `setShowsState (true)`: a filled dot when on, a ring when off. Black alone means
  "selected" in a group of choices.
- **Channel accents are ink tones.** Stem colours mean that stem and nothing else.
- **EQ is read in dB everywhere** (channel page, mixer, source page) through
  `gainscale::eqTextFromDb`; levels and gains stay on the 0-300 scale (100 = as it
  arrives). The channel EQ parameters (`eqDbParam`) show the same dB text to a host, so a
  DAW's automation lane and the app agree; `StemDeckPluginCheck` guards all 24 bands. Mixer
  strip limits are `tokens::mixerStripMin` / `mixerStripMax`.
- **Arrange bar:** the top row acts on the picked block (8 bars longer / shorter, Fade the
  end, Give to B now, Split here, Delete); the bottom row is Play, Record, All tracks,
  Undo, Redo, Tempo, Export mix. At 1024 px the bottom row's minimum widths total about
  604 of 632 px: adding a control there drops Redo (StemDeckBlocksArrangeSmall catches it).
- **Bar buttons that cannot act are outlined with muted words**, never filled or bare text.
  A row of three dead controls is hidden, not shown disabled, when there is nothing for it
  to act on.
- **Colour a TextButton by its `buttonRole` property** (danger, primary, ...): the look
  ignores text colours set on the button. Drop-downs inset their words 14 px like buttons.
- Checked in code only, not rendered: popup menus (row menu, level/pitch pop-up), the
  export finished screen, the unsteady-beat state. Not clicked through by hand.

**Three tiers of visual weight.** A channel strip carries ~40 interactive
controls; at one prominence there is no entry point for the eye. See
`applyDeckControlWeights()`:
- **Hero** — play, cue, level, filter, crossfade assign. The five things reached
  for without looking.
- **Standard** — EQ, pitch, stem gains, sync numerics. Set deliberately.
- **Recessed** — tab strip, cue pads, per-stem FX grid, beat-jump. Navigation and
  configuration, not performance.

It is rendering weight only: every control keeps the same hit target. When you
add a control, put it in a tier — an untiered control defaults to full weight and
competes with the transport.

**An idle channel is a drop target, not a cockpit.** Unloaded track decks take a
narrow fixed column and render the drop CTA; they do not render a full inert
control surface. Width goes to the channels doing work.

**One noun: "channel."** A channel is a track deck, an audio input, or a MIDI
instrument. The add button, the add tile, the count readout and the arranger
lanes all say channel. Do not reintroduce "deck" as a UI noun — the mismatch
(`+ CH` / `CHANNEL` / `DECK A` / "four deck lanes" beside five lanes) reads as
instability even when a user cannot articulate why.

---

## 6. Engineering constraints
Timing quality matters most (heard repeatedly on good speakers). Phase-locked master clock (continuous resample, never snap). Audio-thread discipline (no alloc/lock/IO in callback). Beat-grid editing without reanalysis. Variable-tempo as a full per-beat tempo map. Deep session-wide undo (from the event model). Render determinism. Session-file integrity.

**Library:** SQLite + FTS; background analysis queue; import rekordbox XML / Serato crates / Traktor NML (nobody switches if they lose cues+crates); smart crates; fingerprint dup detection; cloud sync of metadata only.

**Export:** stereo master; mix stems; Ableton `.als` + generic package; cue sheet/tracklist; the session file itself.

---

## 7. Neural stack status

**The neural stack is now actually IN the product.** For most of this project's
history `SATTARI_USE_ONNX` was OFF in every build config and the release script's
default — so every item below describes code that had never been compiled, let
alone run. It is now vendored (`third_party/onnxruntime-osx-universal2-1.22.0`,
gitignored, fetched by `scripts/fetch_onnxruntime.sh`), on by default in
`release_stemdeck.sh`, and both models have been loaded and run for real:
`StemDeckNeuralBeatSmoke` and `StemDeckNeuralKeySmoke` (see §10) exercise the
real `beat-model.onnx` / `keynet.onnx` against generated audio and assert their
confidence values are finite, in range, and actually discriminate — a click
track scores 0.99 beat-confidence against 0.00 for silence; a C-major triad
scores 0.90 key-confidence and is correctly identified as C, against 0.14 for
white noise. **This is still not an accuracy claim** — generated audio proves
the code path executes and produces meaningful numbers, nothing about real
music — but it is the difference between "this code exists" and "this code has
ever run," which for the beat-confidence math genuinely was the gap: enabling
ONNX for the first time immediately surfaced a compile error in it (a
`juce::jmax<size_t>` call resolving against `SIMDRegister` template
instantiation, `NeuralBeatEngine.cpp`), meaning the confidence computation this
whole section describes had never actually been built anywhere before.

Items 1–3 below were open at an earlier review and are closed in the sense that
the mechanism is in place and gated by a test — **not** that it has been
measured on real music.

1. ~~**Load latency.**~~ **DONE.** Decks return playable on the DSP result;
   neural runs on `loadPool` and hot-swaps via `refineAnalysisAsync`. Measured by
   `StemDeckLoadLatency` — a 300 s track is playable in **32 ms** and refined at
   617 ms, against a 200 ms bound. *Synthetic signals only.*
2. ~~**Unconditional neural override.**~~ **DONE for both.** The key model is
   gated on `kNeuralKeyConfidenceFloor` (0.45); the beat model carries a real
   `confidence` (activation strength + grid regularity) and is gated on
   `kNeuralBeatConfidenceFloor` (0.35). Below either floor the DSP answer stands.
   `TrackAnalysis::Source` records which engine won per field, and the deck
   header's NEURAL/DSP chip now actually reads that record — it used to read
   `deckHasNeuralStems()` (true for stems from ANY source, including the demucs
   CLI, and true even in ONNX-disabled builds), so it could and did print NEURAL
   for output the neural engine never touched. **Until 2026-12-08 the analysis
   cache dropped that record:** it stored no provenance, so every cache hit (most
   loads, §4) came back reading DSP and showed a low-confidence key as trusted.
   `AnalysisCache` now stores it in nullable `prov` / `alt_bpm` columns, added by
   `ALTER TABLE` rather than a schema-version bump, so rows that captured
   sessions replay against survive. Pre-provenance rows read as "unchecked".
3. ~~**Downsample aliasing.**~~ **DONE, UNVERIFIED.** A 6th-order Butterworth
   pre-filter now runs before the 22.05 kHz decimation. `LagrangeInterpolator`
   interpolates but does not band-limit, so everything above 11.025 kHz was
   folding down into the band the model reads — cymbals and hats, i.e. exactly
   the transients driving the onset envelope. The synthetic beat tests are
   unchanged by the fix, which is expected: they contain no HF content to alias.
   **This one can only be judged on real material.**
4. ~~**Naive peak-picking** (fixed 0.4 threshold).~~ **DONE, SYNTHETICALLY
   VERIFIED.** `BeatGridDecoder` now decodes neural activations with a
   probabilistic tempo-state/Viterbi path. It preserves clock continuity through
   quiet intros and breakdowns, permits gradual tempo drift, and is covered by
   `StemDeckBeatGridDecoderTest`. Licensed real-music corpus certification remains
   open; the mechanism is no longer fixed-threshold peak picking.

**Teardown.** Destroying a processor while neural refinement was in flight used
to SIGSEGV inside `onnxruntime::RunSince`. Teardown now cancels cooperatively,
terminates in-flight `Session::Run` calls, and joins the pools while the engines
are still alive; `StemDeckReplayHash` probes it. `NeuralStemEngine::separate()`
already had a cancel hook (`shouldCancel` + `cancelPending()`/`SetTerminate()`,
wired end-to-end from `StemProvider::shutdown()`) — but until
`StemDeckStemCancelSmoke` actually ran it against the real model, nobody had
discovered that `cancellationRequested` was a STICKY flag with no reset outside
`load()`: one cancellation left the engine reporting "Inference failed" on
every future call, permanently, for the life of the object. Both neural engines
had this bug (`NeuralBeatEngine`'s was worse — no reset even on reload); both
are now fixed (`Impl::beginOperation()` resets the flag at the start of each
public entry point) and both pass a real cancel-then-reuse test against real
models.

**Verified clean (don't re-litigate):** concurrency (`loadPool{4}` + shared engines —
local buffers + thread-safe `Session::Run`); fallback safety (additive; no model →
DSP stands); chunking fix (commit `02fac82`); cancellation reuse (`NeuralBeatEngine`,
`NeuralStemEngine`, both against real models — see §10).

**Process problem:** this project has repeatedly shipped code "verified" on synthetic/short inputs that fails on real material — and, this review found, has also shipped code that was never even COMPILED (SATTARI_USE_ONNX=OFF hid the beat-confidence bug above from every build, forever, until this review turned ONNX on). **Build a real-corpus, real-length CI test gate before adding features**, and treat "have we ever built this with the feature flag ON" as its own separate question from "does it work" — the second question is meaningless until the first is checked. Accuracy is honestly *unmeasured in StemDeck* — the 45%→56% key figure is a shared-core eval (`core/tools/key_dataset_eval.cpp` on GiantSteps+GTZAN, not this app); beat_this's F-measure is the paper's.

---

## 8. Separation
All four paths are real and now graded on real music (2026-12-12). The `demucs`
CLI (`scripts/setup_stemdeck_demucs.sh`, `StemProvider::runSeparatorCommand`,
model htdemucs), the on-device ONNX path (`NeuralStemEngine`, one-shot
`separate()` and the streamed `separateStreaming()` that writes the cache WAVs
prints and exports use), SCNet through Core ML (`AppleStemEngine` in the app; `stemlab` CLI here), and the live
`RealTimeStemSeparator` (RTSS).

**Material: 20 MUSDB18-HQ test tracks** (full length, 44.1 kHz, true stems;
`validation/separation/musdb18hq-test/`, gitignored, non-commercial research
licence, internal only). Tool: `StemDeckSeparationCheck` (manual, not in ctest),
museval BSS Eval v4 SDR (1 s frames, median per track, median over tracks).
Report: `validation/separation/reports/separation-2026-12-12.txt`.

| SDR dB, 20 tracks, median | drums | bass | other | vocals | avg |
|---|---|---|---|---|---|
| ONNX (one-shot; streamed is identical, below) | 9.61 | 9.11 | 5.86 | 9.10 | **8.42** |
| demucs CLI (htdemucs) | 9.66 | 9.23 | 5.97 | 9.16 | **8.50** |
| SCNet (Core ML) | 9.47 | 9.77 | 6.61 | 8.92 | **8.69** |
| RTSS, raw | -0.03 | -5.44 | -1.06 | -1.51 | -2.01 |
| RTSS, against crossover-matched refs | 0.11 | -1.83 | 0.57 | 1.25 | 0.02 |

- **Published, 50 test tracks:** HT Demucs 8.80 avg (drums 10.05, bass 9.78,
  other 6.42, vocals 8.93); SCNet 9.00. Ours are 0.3 dB lower on 20 of those 50
  tracks, in the same order (SCNet > demucs ~ ONNX). Read that as "the models run
  as published", not as a gap: 20 tracks is a different median.
- **ONNX vs demucs:** the same model, within 0.1 dB per stem. The ONNX path does
  not lose quality against the CLI.
- **The demucs "bass too quiet" question is the material, not the CLI.** On
  track 1 (AM Contra) every model reads bass at -5 to -10 dB SDR and about
  -7 dB level, because that song's synth bass is labelled "other". Two more
  songs (Carlos Gonzalez, Juliet's Rescue) sit near 0 dB bass on all three
  models. Over 20 tracks the demucs bass level is -0.69 dB, the same as ONNX
  (-0.83) and SCNet (-0.63).
- **Speed is not measured cleanly.** The runs shared the Mac with other
  sessions' builds (load 15-370). Typical real-time factor there: SCNet 0.4-1,
  demucs 1-6, ONNX 1-13. Alone on track 1: streamed ONNX 0.9, one-shot 1.2,
  SCNet 0.26.

**Two fixes in `NeuralStemEngine` (2026-12-12).**
- **Streamed output now equals one-shot, sample for sample.** `separateStreaming`
  used its own window grid and blend, so the cache stems (prints, export) were not
  the stems `separate()` gives. Now it runs separate()'s windows and overlap-add,
  emits a provisional head when the window before is not done, and replaces it
  later. Track 1 (AM Contra, 210 s): streamed against one-shot went from 17.8 dB
  apart to identical (254 dB, float rounding); streamed bass SDR -8.16 -> -5.56,
  the one-shot figure. Checked on track 1 only.
- **The first ~109 samples of every track were silent.** The overlap norm rule
  (`norm > 1e-6 ? 1/norm : 1`) zeroed them, as the Hann window is near zero
  there. Fixed; too short to move SDR.

**RTSS is not "sample-exact", and it does not separate.** Its four outputs sum
to an allpass of the input (an LR4 crossover at 180 Hz), not the input: sum
against mix is about -2 dB SNR on these tracks, and level and phase move near
180 Hz. Graded raw it is -2.0 dB SDR; against references run through the same
crossover (so the phase shift costs nothing) it is 0.0 dB, i.e. about the same
as handing each stem the whole mix. 38 of 80 stems match a different source
better than their own. It is a band split with mid/side and transient gating,
fine as a fast preview, not a separator. Do not grade or sell it as one.
It still plays when no AI split was asked for (the quick split, and its prints).

**Fast stems until the neural ones land (2026-12-13).** While a song's AI split
runs, `StemProvider` also runs `SpectralStemSeparator` (STFT soft masks, in
`RealTimeStemSeparator.h`) on a worker over the source file, in 4 s regions near
the playhead, published as `ProgressiveStemBuffer` windows marked `fast`. Neural
windows win where both exist; the deck blends them (150 ms S curve). Nothing runs
on the audio thread and nothing is added to the latency; the four lanes sum to
the input exactly (Music takes the rest). Each region is a bit-exact slice of one
whole-track run, so a non-realtime render or print recomputes it identically
(`DeckPlayer::fillFastTierOffline`). Inside a take the tier holds: the tier at take
start is logged (`stem_tier`), neural windows and the cached set wait for the stop
(`StemProvider::setNeuralHold`), and a replay can pin it (`pinDeckStemTier`). Report:
`validation/separation/reports/live-stems-2026-12-13.txt`.
- **Quality, same 20 MUSDB18-HQ tracks:** 1.02 dB SDR average (drums 1.61, bass
  -0.99, other 1.01, vocals 2.44); 0.90 dB on the 10 tracks not used for tuning.
  Better than RTSS (0.02), far below neural (8.4-8.7). It is a stopgap, not stems.
  Bass is the weak one, about 7 dB too loud.
- **Cost:** 0.24 s of one worker core per 4 s region at load ~56.
- **Seam**, track 1, true stems standing in for neural (the worst case): no added
  high-frequency energy at any seam (-8.9 to 0.0 dB against the louder source).
- **Time to neural stems, track 1:** SCNet (Core ML, load 50-100) 2.7 s warm-up,
  first region 2.7 s later, then 0.54x real time. ONNX (CPU, 2 threads) took 47-60 s
  per 7.8 s window at load 60-240 on this 8-core Mac (0.9x alone, earlier), so on a
  busy Mac it never catches a playing deck. Windows now aim where the playhead will
  be when they land; not yet measured working.
- **Core ML in the desktop app (2026-12-13):** with `-DSTEMDECK_NATIVE_COREML=ON`,
  `StemProvider` uses SCNet and falls back to ONNX when the model will not load or a
  job fails before its first region. Hot cues and the loop start come right after the
  playhead in all three orders. Through the processor (`StemDeckNativeStems`, track 1,
  load 34-62): Core ML stems under the playhead 10.2 s after the request (cold load),
  7.0 s after a jump, whole song 162 s; destroyed mid-separation in 3.7 s; a broken
  model falls back to ONNX.
  **On by default since 2026-12-17** in any Mac build with
  ONNX, and the floor stays macOS 13.3. It needs full Xcode and the model package to
  configure (`-DSTEMDECK_NATIVE_COREML=OFF` opts out). Core ML stems need macOS 14 and
  Apple silicon, checked at run time; everything else uses ONNX. Never run on a real
  macOS 13 or Intel Mac. `docs/notes/stemdeck/CORE_ML_FLOOR_2026-12-17.md`.
- **Fast stems end safely (2026-12-17).** A separation that finishes inside a take waits
  for its stop and the fast stems keep following the playhead; before, a channel with a
  cut stem could pause about 30 s later. A cancelled or failed separation goes back to
  the quick split. With no engine on the Mac at all, the fast stems are the stems.
  All channels get them at once: until 2026-12-17 a second channel got none while the
  first one's song was separating. `StemDeckAutoStemLoad` checks all of this.
- **ONNX stem memory (2026-12-17).** Arena and memory pattern are off and the session
  closes after each separation. Output is bit-identical. Two FMAK songs in the app, ONNX
  path, beat model included: peak 7.1 -> 4.8 GB, held after closing 2950 -> 355 MB
  (part of that from the same setting in the beat model).

**Still open:** listening tests; streamed = one-shot is checked on one track
only. SCNet was graded through the `stemlab` CLI on the same Core ML model the
app's `AppleStemEngine` loads, not through `AppleStemEngine` itself (its
region/tile path is not graded).

---

## 9. The Sattari suite as StemDeck's instrument/effect library
StemDeck is the host; the 42-plugin suite is its library (solves the 42-SKU problem). "A DJ-to-studio environment that ships with 40 key-aware processors." Bundle $199–299.

**Already usable:** Neural Key + session bus (key becomes a *timeline*); Auto Pitch (key-locked stem transposition — highest-value cross-product feature); Morph formant; Harmony Pro; the commodity EQ/Comp/Gate/Heat/Space/Echo/Shimmer as per-stem inserts; Riser/Gate-Seq/Transient/Imager as transition tools.

**Needs work:** Chord Delay, Resonator, Spectral Freeze, Unison, Vocoder. **Big:** VoxSynth in Arrange.

**Must build:** time-stretch engine (blocks tempo re-export — on the critical path); crossfeed monitoring.

**Built (2026-12-12): master limiter with lookahead, LUFS and true-peak metering.**
- `MasterLimiter.h`: stereo-linked, holds the ceiling as TRUE peak (4x oversampled,
  `TruePeak.h`), 2 ms linear attack, 30 ms hold, 180 ms release. It delays the master
  by 119 samples at 44.1 kHz (127 at 48 kHz, about 2.7 ms), reported to the host.
  **Kept on in live use**: 2.7 ms is less than a typical digital DJ mixer adds; a mic
  heard through the master gets it too. Below the ceiling it is bit-exact. Replay stays
  sample-identical (`StemDeckReplayHash`).
- **The master still lines up with the channels, and so does the cue (2026-12-13).**
  The master leaves late by its chain's plug-in latency plus the lookahead
  (`getMasterOutputDelaySamples`). The recorded master drops that many samples at take
  start, and after the stop the audio thread records the same number as they come
  out live, so the tail is the take's own end. The headphone cue is held back
  (`CueDelay.h`, one preallocated ring) by what lies between each tap and the master
  output: the master delay, plus the channel's compensation, plus for a track's
  pre-fader tap its stem and channel plug-ins. `StemDeckMasterAlignment`, generated
  signals, a 300-sample delay insert on the master: master file against the input
  channel's file, best lag 0, -332 dB left over, with and without the insert, the tail
  included when the callback runs on its own thread; cue against master, lag 0 for an
  input and for a track held back 300 samples by another channel's insert (without
  the hold-back the cue would lead by 427 and 1027 samples). Limits: when no callback
  comes after the stop (a test or offline render on the same thread, a device that
  has stopped), the limiter's held samples are written exactly but what a master
  plug-in still held is written as silence. A master-chain edit mid-take is not
  followed. A channel with its own plug-in latency keeps the master's channel
  compensation in the master file, as before. Library preview in the cue is not held
  back (it is not on the master).
- `LoudnessMeter.h`: one BS.1770-4 / EBU R128 analyser (momentary, short-term,
  integrated with gating, loudness range, true peak) used by the live meter, export
  and tests. The Blocks master page shows loudness now, last 3 s, whole mix, range,
  highest true peak (red over the ceiling) and true-peak bars with the ceiling line.
- **Meter conformance, on synthetic EBU reference signals** (generated to EBU Tech
  3341 cases 1-5, 9, 12, 15-19 and Tech 3342 cases 1-4, at 44.1 and 48 kHz;
  `StemDeckLoudnessTest`): every loudness case within 0.04 LU (tolerance 0.1), loudness
  range exact (tolerance 1 LU), true peak within 0.004 dB (tolerance +0.2/-0.4),
  including an 18 kHz tone the old meter under-read. K-weighting matches the
  coefficients printed in BS.1770-4 at 48 kHz. Not checked: surround (case 6) and
  the authentic-programme cases 7-8.
- **Export loudness** (master page, Export loudness: as performed / -16 / -14 / -9
  LUFS; project state, not a host parameter): the export job measures, sets the
  level, re-measures through the limiter, and reports LUFS and dBTP of the written
  file. `StemDeckExportLoudness`, generated material: aimed at -14, the file reads
  -14.00 LUFS at -1.12 dBTP; below the ceiling the export is the source unshifted
  (-138 dBFS, 24-bit rounding). Not tried on a real mix yet. The phone export of an
  edited mix uses the same target, job and report (2026-12-13); aligned tracks keep
  their levels. Checked only by compiling `MobileArrangement.cpp` for macOS with the
  mobile define (syntax only): the iOS build needs the iOS 26.2 platform, not
  installed, and the phone desktop preview is a separate project not built here, so
  the phone export has not been run.

**Integration caution:** wire 3–4 inserts first (EQ, Comp, Auto Pitch, one effect), prove hosting + render determinism, then expand.

---

## 10. Build order

**Done** (each has a test target; all on synthetic material unless noted):

1. ~~Analysis cache (SQLite, content-hashed)~~ — `AnalysisCache.{h,cpp}` over real
   `sqlite3`; `StemDeckAnalysisCacheTest`.
2. ~~Capture event format + session schema~~ — the one-way door, and it held.
   `EventStream.h`, `docs/event-stream-schema.md`, `docs/session-schema.md`.
   `StemDeckReplayHash` proves replay is **sample-identical** to the live pass.
3. ~~Fix the two open review issues~~ — see §7. Load latency is measured and
   closed; key confidence gating is in, beat gating is blocked on the model
   wrapper rather than skipped.

**Next — and item 4 is now the thing actually holding everything up:**

4. **Real-corpus test gate in CI** — **BUILT, NOT YET FED.** `StemDeckCorpusGate`
   grades the *effective* answer (the confidence-gated DSP/neural combination the
   app actually uses), reports DSP and neural separately so you can see whether
   the model earns its override, flags BPM octave errors distinctly from being
   lost, and refuses corpora that grade only one dimension. Generated audio is
   **measured** and rejected, not taken on trust — `StemDeckCorpusSelfTest` runs
   with the contracts and guards that detector.

   **First real-music number (key only, 2026-12-06).** `scripts/fetch_fmak_corpus.py`
   (FMAK labels on commercially-licensed FMA audio, `110-124.zip`) → 30 tracks,
   143 min, `REAL_CORPUS_KEY_OK`:

   | Key, 30 real tracks | exact | MIREX |
   |---|---|---|
   | Effective (what the app shows) | **80.0%** (24/30) | 84.0% |
   | DSP alone | 63.3% | 72.7% |
   | Neural alone | 76.7% | — |

   The confidence gate earns its keep: the combination beats either engine.
   Misses: 2 fifths, 2 semitones, 1 parallel, 1 unrelated. Small corpus, mostly
   two artists, so treat ±10 points as noise. Two 1920s recordings were excluded
   (`EXCLUDED_TRACKS`): the generated-audio guard correctly cannot tell them
   from tones.

   **First real-music tempo number (2026-12-07).** 36 GiantSteps Tempo tracks
   (2-minute Beatport previews, EDM, already on disk from key training;
   `validation/giantsteps-local/`), graded against the v2 tap labels, with the
   v1 forum labels reported alongside:

   | Tempo, 36 real tracks | Acc1 (4%) | Acc2 (+octaves) | within 0.5 BPM of v1 |
   |---|---|---|---|
   | Effective (what the app shows) | **86.1%** | 91.7% | 72.2% |
   | DSP alone | 88.9% | 88.9% | 69.4% |
   | Neural alone | 86.1% | 91.7% | 72.2% |

   - **The frame-quantisation fix is confirmed on real music.** Estimates now
     land on whole-number tempos (128.00, 120.00, 175.00) that match the v1
     labels on 26 of 36 tracks. "Within 0.5 BPM of v2" is only 11%, because v2
     tap labels sit about 1 BPM off v1 on most tracks. That is label noise, not
     ours. On FMAK, DSP values that used to sit on the lattice (129.199,
     135.999, 123.05) now read 127.998, 137.994 and 182.00.
   - **DSP went from 58.3% to 88.9% Acc1 on these 36 in two fixes**: the
     octave guard's salience comb stepped by whole frames (fixed: fractional
     period), and DSP read drum & bass at exactly 2/3 tempo, so the guard now
     also tries x1.5 **upward only** (allowing x2/3 pushed 7 correct house
     tracks down). **The full set below showed 88.9% was optimistic: DSP was
     72.1% on 657 tracks**, with the 2/3 misread its main failure. Retuning the
     guard on that set took it to 80.4%.

   **Full GiantSteps Tempo set (2026-12-08).** 661 previews downloaded with the
   owner's OK (`validation/giantsteps-full/`, gitignored, md5-checked). 657
   graded; 2 rejected by the generated-audio guard (LOFI encodes with nothing
   above 8 kHz) and 2 ungradeable. Run in 4 shards, about 25 minutes. Figures
   are from the run with the retuned DSP guard compiled in (`run4`).

   | Tempo, 657 real tracks | Acc1 (4%) | Acc2 (+octaves) |
   |---|---|---|
   | Effective (what the app shows) | **87.7%** | 93.5% |
   | DSP alone | 80.4% (was 72.1%) | 87.7% (was 78.1%) |
   | Neural alone | 87.7% | 93.5% |

   | Engine cross-check | tracks | shown tempo right | DSP right | neural right |
   |---|---|---|---|---|
   | Agreed (within 4%) | 521 (79%) | **95.4%** | 95.2% | 95.4% |
   | Disputed | 136 (21%) | 58.1% | 23.5% | 58.1% |

   - **Beat confidence does not gate; engine agreement flags bad tempos
     instead.** Neural cleared its floor on every track. `TrackAnalysis::TempoCheck`
     records agree/dispute (4% is the standard Acc1 tolerance, not tuned), the
     cache stores it, the BPM chip shows `?` in amber, and the tempo panel names
     the other engine's answer. An agreed tempo is right 95.4% of the time
     (100% allowing octaves); a disputed one 58%.
   - **DSP 3:2 guard retuned on the full set (2026-12-09).** Two bands: up to
     180 BPM the x1.5 candidate needs 0.8 of the current salience, from 180 to
     210 it still needs the old 1.05. Fixes 57 tracks (all labelled 160-180,
     mostly drum & bass) and breaks 3 (near 110, now read at 165). It gains on
     every one of 200 random halves. What the app SHOWS is unchanged at 87.7%,
     because neural wins whenever it runs; the gain is for DSP-only builds, the
     first answer before neural refinement lands, and fewer false `?` marks.
   - **Check tempo changes on FMAK as well as GiantSteps.** A single 0.8 / 180
     band was tried first. It passed held-out validation on the all-EDM set
     (79.9%) and still cut three FMAK tracks to 2/3 of their tempo (182 -> 121
     where neural read 182). With two bands no FMAK DSP tempo moves. FMAK has no
     tempo labels, so this is a regression check, not an accuracy figure.
   - **The cost, stated plainly:** of 81 wrong shown tempos the `?` now flags 57,
     down from 65. The 8 newly agreed-but-wrong tracks are labelled at half time
     (79-88 BPM) where both engines read about double. False alarms fell from 133
     to 79.
   - **Cached analyses keep their old DSP tempo and `?`** until re-analysed.
     Rows are pinned for session replay, so this is deliberate.
   - **Who wins a dispute: neural, now on evidence.** 58% vs 24%. A
     low-confidence tie-break (use DSP below neural confidence 0.65) was tested
     on 200 random half/half splits: it gains about 1 track in 328 held out and
     loses in 1 split in 10 (tested before the guard retune). Not shipped.
   - **Disputes by DSP/neural ratio:** DSP at 2/3 of neural, 7 tracks,
     down from 70 (neural right 6, DSP right 0); not a simple ratio, 82 (42 / 21);
     DSP at 2x, 29 (23 / 6); DSP at 3/4, 11 (4 / 4). So the panel offers the other
     engine's tempo as a one-click fix except in the 2/3 case, where it has
     never been right.
   - **Tempo correction is real now.** The panel's /2 x2 x1.5 x2/3 buttons set
     the captured `TempoInterpretation` parameter (3:2 and 2:3 appended). It
     also scales the Anchor and Groove warp grid. Before, those modes ignored
     the interpretation entirely, so half/double time did nothing there
     (`expectTempoInterpretationCorrectsTheGrid` in the architecture contract
     fails on the old code).
   - **Still uncertified:** beat PHASE and downbeat (no labels), meter,
     long-range drift (the previews are 2 minutes), and every genre that is not
     EDM. The anti-alias fix and load-latency figures are still synthetic.
   - **DSP tempo curve held within 15% of the song tempo (2026-12-18, kMethod 3).**
     It was 0.6x-1.4x and could lock on 2/3, which put beats 1.5 beats apart on a
     generated song with off-beat hats. On 30 FMAK + 625 GiantSteps: shown tempo
     unchanged on all; DSP beats against neural, mean F 0.70 -> 0.77 (FMAK) and
     0.52 -> 0.57 (GiantSteps). 29 GiantSteps songs regress (22 from on-beat to
     lost, 7 to the off-beat), and off-beat locks rise among the worsened songs
     (41 -> 79). A low-band phase pick follows, judged on held-out songs.

   **Key held through all of it:** FMAK re-run after the tempo fixes gave 80.0%
   exact / 84.0% MIREX, identical to before.

   **First real-music sound measurement (2026-12-10).** `StemDeckSoundCheck` on the
   30 full-length FMAK songs (143 min, all 44.1 kHz). It runs the real playback code
   but is run by hand, not in CI (it needs the songs).

   | 30 real songs | typical | worst |
   |---|---|---|
   | Untouched playback, difference from the file | -151.3 dB | -151.3 dB |
   | Untouched playback, level error | 0.000 dB | 0.000 dB |
   | Played at another sample rate, difference from ideal | -77.0 dB | -43.3 dB |
   | Two songs at once, limiter distortion measure, old limiter | -23.5 dB | -21.3 dB |
   | Same, new limiter (29 songs) | -30.6 dB | -29.4 dB |
   | Same, lookahead limiter (2026-12-12, 29 songs) | -30.6 dB | -29.1 dB |

   - Three faults were found and fixed to get here: the EQ took up to 1.9 dB off
     every track with all knobs at zero (now bit-exact), long files and arrangement
     clips used linear interpolation, and the limiter let go too fast.
   - The 2026-12-10 limiter is about 1.5 dB quieter than the old one on the same
     material.
   - **True peak, same 29 song pairs, ceiling -1 (2026-12-12,
     `validation/fmak/reports/limiter-lookahead-2026-12-12.txt`).** The two songs
     summed peak at +5.1 dBTP typical, +6.3 worst. The no-lookahead limiters held the
     sample peak but not the true peak:

     | Ceiling -1, 29 real song pairs | true peak typical | worst | 4x points over -1 dBTP, typical / worst |
     |---|---|---|---|
     | oldest limiter | +0.3 dBTP | +2.4 dBTP | 22,505 / 47,435 |
     | 2026-12-10 limiter | 0.0 dBTP | +2.0 dBTP | 3,307 / 6,882 |
     | lookahead limiter (now in the app) | **-1.03 dBTP** | **-1.03 dBTP** | **0 / 0** |

     Same level as the 2026-12-10 limiter (0.0 dB), same distortion measure (-30.6 dB
     typical, -29.1 worst against -29.4), and the guard clip behind it never acted.
     Numbers, not ears: no listening test yet.
   - **Key lock and tempo change (2026-12-11, `StemDeckStretchCheck`, same 30 songs,
     x128/124):** pitch held within 0.3 cents live and in export (plain tape speed
     moves it 55); onset sharpness 0.985 live, 0.988 export, against 0.987 for tape
     speed, which does not stretch at all; +1 semitone lands at 99.9 cents with no
     drift (0.3 ms). Reports: `validation/fmak/reports/stretch-check-2026-12-11.txt`.
   - **Timing against the project grid (2026-12-12, all 30 FMAK songs, x128/124).**
     Earlier figures here (12 songs, "sharpness drops about 0.02", "one beatless
     song 116 -> 147 ms") came from a faulty measure and grader. Both are fixed:
     - **Sharpness:** the old least-squares line was pulled off by wrong matches. It
       read plain tape speed as low as 0.28. Now the slope is the known speed and
       stray matches are dropped, and a dense map (every 1 s) follows modes that
       vary speed. On tape and export, all three maps agree within 0.002 on every
       song.
     - **Grader:** it now grades 28 of 30 songs, against 12 before. It reads the
       beat or half beat, judges each window against the music's own noise, and
       picks windows on the song. Half-beat slips are counted separately, because
       the half-beat reading cannot see them.

     | Mode | typical off grid | within 20 ms | half-beat slips | sharpness |
     |---|---|---|---|---|
     | Strict, follows the beats (default) | **11.1 ms** | **24 / 28** | **55 / 935** | 0.985 |
     | Strict, straight | 20.0 ms | 15 / 28 | 143 / 935 | 0.985 |
     | Groove (2026-12-17: follows tempo too, now the default Groove) | 11.1 ms | 24 / 28 | 54 / 935 | 0.982 |
     | Groove before 2026-12-17 | 15.8 ms | 15 / 28 | 152 / 935 | 0.965 |
     | Anchor | 20.0 ms | 14 / 28 | 60 / 935 | 0.913 |

     The songs at their own tempo: 21.1 ms typical, 141 slips. Strict stays the
     default.
     - **Following does not blur hits:** 0.985 either way. The worst cost is 0.012
       on one song. Smoother speed changes moved it by at most 0.002, so they are
       not shipped.
     - **Refused songs:** Strict refuses 7 songs (more than 30% of beats off the
       beat, e.g. 115664 at 42%). Forcing them to follow helped little (101 -> 83 ms
       on 115664) and made the speed jumpier, so the rule stays. Anchor does better
       on three of them (115664 7.8 ms against 101.5) but loses on 121216 (111 against
       20) and blurs (0.77-0.89). An automatic fallback is not built.
       Per song, typical ms off the grid / sharpness, Strict against Anchor:

       | song | Strict | Anchor |
       |---|---|---|
       | 115664 | 101.5 / 0.989 | 7.8 / 0.894 |
       | 115674 | 85.2 / 0.988 | 9.7 / 0.888 |
       | 115676 | 155.4 / 0.985 | 20.0 / 0.769 |
       | 115666 | 16.0 / 0.985 | 66.7 / 0.864 |
       | 121216 | 19.8 / 0.960 | 111.1 / 0.771 |
       | 121213 | no clear beat to grade, 0.973 | 0.708 |

       Anchor wins 3, loses 2, one cannot be graded; only 6 of the 7 are identified.
     - **An unsteady song is named, not lined up (2026-12-18, 158f663).** With DSP
       beats, the bar count used to count the wandering beats while Strict plays a
       straight line, so Line up and the bar message could disagree with what was
       heard. `BeatSyncEngine::playedSourceSample` inverts the projection;
       `DeckBarGrid` counts what plays, `getDeckBarGrid` marks it `unsteady`, and the
       board says "B's beat isn't steady, so it plays to a straight line", dimmed, with
       no Line up offered.
     - **A kick-band phase pick for DSP beats was measured and not shipped
       (2026-12-19).** Rule chosen on a tune set, held-out songs read once (FMAK +
       GiantSteps): mean F 0.581 -> 0.587, but regressions 14 -> 16 and off-beat locks
       above the old curve's 67. Most of the curve fix's regressions are songs that went
       from on-beat to lost, which a phase shift cannot recover; the DSP global tempo is
       the next lever. `docs/notes/stemdeck/KICK_PHASE_2026-12-19.md`.
     - **112369:** it follows, and following helps: 2.1 ms against 28.4 straight.
       The old "worse" figure came from the old grader.
     - **Worst case of following:** 121208, 8.7 ms against 2.1 ms straight.

     `validation/fmak/reports/sync-timing-2026-12-12.txt`.
   - **Neural refinement of long songs used to drop fields** (until 2026-12-11): it
     copied the placeholder load-time analysis, so the refined result, also cached as
     the newest version, had no length, transients or structure. Fixed, and such
     cache rows are now re-analysed.
   - **The neural pass no longer lands mid-take (2026-12-12).** A finished result
     waits (`hasWaitingDeckAnalysis`) while any take or intent capture runs or the
     deck plays (Play or a Session clip). The 30 Hz deferred-action timer applies it
     at the next stop, or the user accepts it (`applyWaitingDeckAnalysis`, refused
     mid-take). A take therefore runs on one analysis version. The take log
     records it as `analysis_version`. `pinDeckAnalysisVersion` replays on that
     exact cached version, BPM parameter included. `StemDeckAnalysisHold`: the pass
     finished mid-take, the grid did not move, it was applied at the stop, and the
     pinned replay was sample-identical to the take, 6 of 6 runs.
     `StemDeckSessionClips` loads with the neural pass again: 8 of 8 runs. Both use
     a generated click/tone track.
     - **"New grid" chip:** it shows on the channel while a result waits. Tap to use it;
       during a take it is refused and the bar says why. `StemDeckBlocks_grid-chip_*`.
     - **The take's stream carries what it started on:** a `trackLoad` event (analysis
       version) and a `stemTier` event per loaded channel. `applyEvent` pins both.
       **The app has no screen that replays a stream yet**; tests do. Arrange plays the
       take's prints and recordings, so it does not re-analyse and needs no pin.
     - **No more cache row per load:** a neural result equal to a stored version reuses
       that version.
   - **Moves are captured where they are heard, and replay exactly (2026-12-13 to 17).**
     From the first production clock until 2026-12-13, a UI move was stamped one block
     before it sounded (11.6 ms at 512 / 44.1 kHz), and a move made while a block
     rendered could not be stamped right at all. Now a block copies every parameter at
     its start, other UI moves (seek, loops, mute, sends, input settings, pads, chain
     mix...) wait for a block start, and each move is stamped at the first block that
     played it. Capture on the audio thread uses a lock-free queue, not a mutex.
     Rules, flag and limits: `docs/event-stream-schema.md` §6.
     - `StemDeckAnalysisHold`, generated click/tone track, 60 s take at real-time pace:
       4876 host automation events (nearly one per block), 2820 stem switches, 940 direct
       parameter writes, 219 seek, loop and mute moves: **0 dropped, replay
       sample-identical.** One machine, one mix of moves. The block copy (339 parameters)
       costs about 3 us in a standalone copy of the loop.
     - Contract suite 2026-12-17, 12:17: 87 of 87. 20:10, with the Groove and stem-print
       work below: 92 of 92, both old-take sets (`StemDeckOldTakes` from 239424f,
       `StemDeckOldTakes_6de08af`, 25 takes each) sample-identical.
     - **Groove follows the tempo (2026-12-17).** Its beat filter fell up to 0.15 beat behind
       on a song whose tempo moves, so it dropped the last beats (22 ms on the contract's
       120 -> 124 song, now 0.43). New Groove takes carry `kFlagGrooveFollows`; older ones
       replay on the old rule. Strict has the same weakness on songs whose tempo moves more
       than about 1.5% against the neural beats. Strict was measured with the same fix
       (2026-12-19): better against the neural beats, worse against the music through real
       playback at x128/124 (63 GiantSteps songs, mean 13.9 -> 16.5 ms; FMAK unchanged but
       115679 28.7 -> 57.1 ms). Not changed: the drift is in where the beats are placed, not
       in Strict's map. `docs/notes/stemdeck/STRICT_DRIFT_2026-12-19.md`.
     - **Line up and the bar message use one count** (`DeckBarGrid.h`, `getDeckBarGrid`).
       The "Bars are N beats apart" message used to count from the song's first beat while
       Line up used the downbeat, so it could stay after a correct line-up. 192 starting
       places, 0 wrong. Reopening a project keeps a nudged tempo (it used to reset).
     - **Sync against the actual kicks, not our own beats (2026-12-17):** GiantSteps
       clear-kick pairs, 1 of 5 within 10 ms typical, attacks 2-13 ms apart, and some
       pairs drift 14-25 ms inside one take. A per-song beat offset was designed and tested
       on held-out songs; it gained about 1 ms and was not shipped. The drift is open.
     - Old streams replay as they always did, one block early included. `StemDeckOldTakes`:
       25 takes recorded by the code at `239424f` (generated click track, fixed grid, all four
       sync modes, jumps, loops, cues, nudges, two channels) replay sample-identical. Not
       covered: hosted plug-ins, AI stems, real songs. On another processor or macOS version
       the test checks song position only.
     - **Reading state back right after a dispatched non-parameter move during a take
       gives the old value until the next block.** With no audio running it applies at once.
     - Not exact: hosted plug-in parameters and per-insert bypass, adding or removing a
       channel or loading a track mid-take, scene and clip launches. Each can sound one
       block before its stamp.
     - Two more bugs found this way. The "this is my own echo" flag was shared by all
       threads, so host automation arriving during a UI move was heard but not captured.
       And the loudness meter's thread was force-killed at shutdown on a busy Mac and
       could die holding a lock, which hung the next processor for 70 minutes; it is now
       asked to stop and waited for.
   - **Not measured:** stem separation quality, and any listening test. These are
     numbers, not ears.

   Tests: `StemDeckBeatGridDecoderTest` (128, 174, 92.3 and 140 BPM to 0.05 BPM;
   confirmed to fail on the old code) and `StemDeckBeatDetectTest` (90 to 174 BPM
   to 0.15 BPM) both pass, and the contract suite passed 46/46 at that point.
5. ~~Basic arrangement view~~ — Blocks Arrange, over the existing timeline model.
   Gated by `StemDeckBlocksArrange`: performs a two-track take, checks the stem
   blocks play back as performed (-113 dB difference on one track, -34 dB during
   the blend), then presses the real buttons, undoes, saves and reloads.
   *Generated audio only.* Building it exposed a bug that is now fixed: in a
   faster-than-real-time host bounce, channels longer than the in-memory limit
   outran their disk reader and printed silence, with nothing counted as dropped.
6. Demucs two-tier + pre-separation cache. Also: give `NeuralStemEngine::separate()`
   a cancel hook (§7) — its `onProgress` callback is the place.
7. Library DB + rekordbox/Serato/Traktor import. **Import is in**
   (`DjLibraryImport.h`, Tools > Import a DJ library): rekordbox XML, Traktor NML
   and a `_Serato_` folder bring crates/playlists (kept as library crates) and hot
   cues. Serato cues, loops and beat grids are read from the Markers2 and BeatGrid
   tags in MP3 (ID3), FLAC (Vorbis comment), MP4/M4A (`----:com.serato.dj` atoms)
   and AIFF/WAV (ID3 chunk). Cue names and colours are read from all three apps
   (NML has no colours).
   - **Beat grids are opt-in (2026-12-12).** Our analysis stands by default. After
     an import the app asks "Use X's beat grids?". On yes, a constant-tempo grid
     is applied through the captured `Bpm`, `Downbeat`, `BeatOffset`,
     `SyncMode` (Strict) and `TempoInterpretation` params, so it is in the take's
     event stream. Grids that change tempo are read but not offered. When their
     tempo and ours differ by more than 0.5%, the status line shows both.
     Limit: when the library tempo is within 0.1% of ours and the beats are
     neural, Strict follows our beat phase, not the library's anchor.
   - **Memory cues and loops are stored, not shown.** They are kept in
     `dj-library-import.json` and counted in the import status line. The app has
     no saved-loop slots or memory-cue list; a hot loop's start lands on its
     pad. Cue names and colours are stored but not drawn on the pads yet.
   - **What is tested.** `StemDeckLibraryImport` checks every format against
     files **written by the test** to the published layouts, **not by rekordbox,
     Traktor or Serato**: rekordbox XML, Traktor NML, Serato `database V2`, crates,
     and MP3/FLAC/M4A/AIFF/WAV tags. It also checks that an applied library grid
     lands on the same beats in `BeatSyncEngine` (within 2e-6 ms), and that
     applying it records Bpm/Downbeat/SyncMode events in a take on the real
     processor. **The only file written by a real app that has been read** is one
     Serato `database V2` in `~/Music/_Serato_`: 2 tracks with tempo and key, no
     crates. Its 2 MP3s are not on this Mac, so no real Serato tag has been read.
     No rekordbox or Traktor export from the real apps has been read.
8. MIDI learn mapping.
9. Time-stretch engine (blocks tempo re-export).
10. GPU waveform renderer + visual language.
11. Capture → arrange → export pipeline complete (the differentiator).
12. Suite integration as stem inserts (3–4 first).
13. Harmonic tools on the key model.

1–8 make it a real program. 9–13 are why anyone switches.

---

## 11. Standing instructions for Claude
- Prefer the most complete implementation, not a minimal version.
- Be direct, honest, decisive. Don't soften findings. If a request is wrong, say why.
- **Do not claim "verified" without testing on real, full-length material.** Burned three times.
- Flag one-way doors explicitly.
- Scope honestly. This is a very large amount of work for one person; when a request implies months, say so.
