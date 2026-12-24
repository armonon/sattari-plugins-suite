# StemDeck: one product on phone, tablet, computer and web

Written 2026-12-23 from a read of `codex/iphone-studio` (commit `281ca2c`) and every
other branch. Nothing was built or run for this document. Where a claim comes from an
earlier note in the repo rather than from this read, it says so.

## 1. Where things stand

### Branch map

| Branch | State against `codex/iphone-studio` | What to do |
|---|---|---|
| `codex/iphone-studio` | **The trunk.** 440 commits, last 2026-12-23 | Work here |
| 13 `songboard-*` and `timing-*` branches | All fully merged (0 commits ahead) | Delete after the trunk is backed up |
| `claude/stemdecl-unified-platform-experience-233c93` (this worktree), `fix/critical-review-findings`, `origin/unified` | 141 to 147 commits behind, nothing of their own | Retire; they still show the dark UI and no phone code |
| `origin/fix/review-round-2` | 8 commits from 2026-08-28 not in the trunk: Auto Pitch 64-sample low latency, a plug-in sandbox crash fix, release-gate fixes, a website fix | Triage one by one; the sandbox was reworked later, so that one may be superseded |
| `origin/te-migration` | 1 commit not in the trunk (crossfader curves, 2026-07-12) | Check whether the trunk already has it under another commit |

Two risks found while mapping:

- **The trunk has no copy off this Mac.** `origin` in this checkout is a local folder
  (`/Users/lillypad/Projects/StemDeck copy`), not GitHub. The trunk was pushed there on
  2026-12-23, which is a second copy on the same disk. The GitHub repository
  (`armonon/sattari-plugins-suite`) is **public** and does not have this branch.
- **The disk is full.** 7 GB free of 926 GB on 2026-12-23. A full app build needs several.
- **The main checkout has five modified files not committed** (`MainPluginEditor.h`,
  `MainPluginEditor_ArrangementStems.cpp`, `MainPluginEditor_BlocksArrange.cpp`,
  `MainPluginProcessor.cpp`, `MainPluginProcessor.h`).

### Code map

| Layer | Shared by every platform today? | Notes |
|---|---|---|
| Event stream, session, arrangement, replay | Yes | One source list (`StemDeckSources.cmake`) feeds desktop and phone |
| Audio engine (channels, sync, time/pitch, FX, capture, export) | Yes | Phone uses the same bar grid as desktop (`MobileBarGrid.h` wraps `getDeckBarGrid`) |
| Stem separation | Partly | Core ML (Apple silicon, iOS), ONNX (Intel Mac, Windows), quick split everywhere |
| Design tokens | **No** | `DesignTokens.h` and `MobileDesignTokens.h` |
| Screens | **No** | Desktop: `MainPluginEditor_*` plus `Blocks*` views. Phone: `MobilePluginEditor`, `MobilePerformance`, `MobileArrangement`, `MobileLibrary`, `MobileChannelCard`. Two libraries, two arrangers |
| Drawing | Shared, and slow | Software painting on 10 to 30 Hz timers. No GPU path on any platform |
| Session sync between devices | Does not exist | `.stemdeck` packages move by hand |

### Platform map

| Platform | State | Proven on the real thing? |
|---|---|---|
| Mac (app, AU, VST3) | Most complete; release dry run passed per the last commit | Yes, on this Mac |
| iPhone | Full app builds; runs in the simulator and as a Mac preview | **No physical iPhone run** |
| iPad | Target is declared; no tablet layout (one pixel test, `compactLayout()`) | No |
| Windows | Port written on `songboard-windows`, merged | **Never compiled on Windows** |
| Web | Marketing page only | Not applicable |

### A decision the brief needs

`CLAUDE.md` section 1 says StemDeck is for studio mixes, "not playing live gigs", and lists
live features as out of scope. The goal now stated is a premier tool for live performance.
These conflict. The recommended reading, used in the rest of this plan: **a live
performance instrument whose every move is captured and editable afterwards.** That keeps
the event stream as the centre and adds the live items that make a performance
dependable (tempo link, controllers, a stage mode). It still leaves out club-booth
hardware (CDJ and HID integration) and streaming services.

## 2. What each device is for

One product does not mean the same screen everywhere. It means the same session, the
same words, the same look and the same sound, with each device doing what it is best at.

| | Phone | Tablet | Computer | Web |
|---|---|---|---|---|
| Role | Perform anywhere, capture ideas, control the computer | The main performance surface | Arrange, finish, export, host plug-ins | Share and listen |
| Perform | One channel in focus, crossfader and stems always reachable | Two to four channels, full mixer, pads | Everything, plus controller mapping | No |
| Arrange | Trim, cut, level, quick fixes | Full timeline with touch and pencil | Full timeline, keyboard, export centre | View only |
| Library | Search, crates, queue | The same, plus drag to channels | The same, plus imports from other DJ software | No |

## 3. The plan in phases

Durations assume one person working with agents. Together this is five to six months.
Phases 2 and 3 can overlap; the rest are in order.

### Phase 0: Secure the work (days)

- Put `codex/iphone-studio` somewhere off this Mac (the GitHub repository is public: decide
  whether that is where it goes) and commit or discard the five loose files.
- Free disk space: 7 GB is not enough to build.
- Triage the nine old commits that never reached the trunk.
- Delete the merged branches and worktrees; retire the stale ones.
- Update `CLAUDE.md` section 1 with the positioning decision above.
- Pick one name. StemDeck, Songboard and Sattari StemDeck all appear today.

Done when: one branch, backed up, one name, one brief.

### Phase 1: Prove what exists on real devices (1 to 2 weeks)

- Run the owner's test flow on a physical iPhone and a physical iPad: two songs, match,
  perform, drums off live, arrange, export. Record heat, memory, audio dropouts,
  separation time, and behaviour on calls, route changes and backgrounding.
- First Windows configure, compile and run. Expect compile errors; the port note says so.
- Re-run the phone flow test on real song pairs now that the shared bar grid is merged.
  The last recorded result (2026-12-17, before the merge) was 110 to 225 ms off.

Done when: a table of measured numbers per device replaces every "not yet run" line.

### Phase 2: One set of screens (4 to 6 weeks)

- One token file. `MobileDesignTokens.h` becomes a size scale inside `DesignTokens.h`.
- Three size classes, chosen by available space and input, never by platform:
  compact (phone), regular (tablet, small window), wide (computer). `LayoutStack`
  already does the hard part.
- The `Blocks*` views become the only screens. Fold the phone screens into them one at a
  time: Perform, then Library, then Arrange, then Master and Export. Delete each `Mobile*`
  file as its screen lands.
- Input parity: every action reachable by touch, pointer and keyboard. Minimum target
  44 points in compact and regular.
- Render tests at six sizes: 320x568, 390x844, 820x1180, 1180x820, 1280x800, 1680x1050.

Done when: no `Mobile*` screen file is left and a tablet shows a designed layout.

**One-way door.** This commits to JUCE for the interface on every platform. The
alternative is SwiftUI on Apple devices: a more native feel, at the cost of two
interfaces for good. For one person, one interface is the right call.

### Phase 3: Frame rate and feel (3 to 4 weeks)

- GPU waveforms: Metal on Apple devices, Direct2D on Windows. Stem-coloured, zoomable,
  at the display's refresh rate (120 Hz on recent iPhones, iPads and MacBooks).
- The playhead position comes from the audio clock on every frame, not from a UI timer.
- A written latency budget from touch to sound, measured per device.
- Haptics on phone and tablet for beat snap, cue set and loop close.
- Nothing blocks the interface thread: a test that fails on any frame over 16 ms during
  the owner's flow.

Done when: the flow holds 60 frames a second on the oldest supported phone.

### Phase 4: Continuity between devices (3 to 4 weeks)

- Sessions become documents the system understands, stored in iCloud Drive on Apple
  devices and in any synced folder on Windows.
- Songs are found again by content hash, so a session opens on another device even when
  the files live somewhere else. Analysis and stems travel with the session or are
  rebuilt in the background.
- A simple rule for two devices editing at once: keep both, never merge silently.
- A test that renders the same session on Mac, iPhone and Windows and compares results.

Done when: a set performed on a tablet opens on the computer, in Arrange, with nothing
missing.

**One-way door.** The session file gets a version number and an upgrade path here.
Every later release must open files from this point on.

### Phase 5: Live power (4 to 6 weeks)

The section 4 items marked "Phase 5". Tempo link and controller templates first, since
they decide whether a performer can use it on stage at all.

### Phase 6: Windows release and the effects suite everywhere (3 to 4 weeks)

- Signed Windows installer after phase 1's fixes.
- The first four suite effects as stem inserts on every platform, including phone and
  tablet (they compile from the same source; plug-in hosting stays computer only).

### Phase 7: Web (2 to 3 weeks)

**The share page is built (2026-12-24).** Export > Share page writes a folder: `index.html`,
`mix.js`, the mix as AAC (`mix.m4a`, 256 kbit/s; FLAC where the system has no AAC
encoder) and a read-me. The page plays the mix, lists the tracks with the times each takes
over, and draws every stem block of every channel in its stem colour with fades as
slants. Press a track, a marker or the timeline to jump; "Copy link" gives an address that
starts at that moment (`#t=754`). Day and night pages: it follows the system and the
Night button overrides that. It works opened from disk or uploaded to any web host, and
loads nothing from anywhere else. `SharePage.h`, `SharePageTemplate.h`, `ShareAudio.cpp`.

- Checked: `StemDeckDesktopExport` presses the real button on a generated two-song take and
  reads the folder back (audio length and level, tracks, rows, escaping, cancel). The page
  was run in the in-app browser (Chromium) with a sample folder, desktop and phone width,
  day and night: play, pause, track and marker jumps, timeline drag, slider, arrow keys,
  space, a link to a moment.
- Not checked: Safari, Firefox, a real phone, a real web host, a real mix, Windows (FLAC
  path compiles there but was not run). A host must answer range requests for jumping to
  work; ordinary hosts do.
- There is no upload from the app and no hosting: the user puts the folder online. Anyone
  with the link can save the audio.

A full web version of the app means porting the engine to
WebAssembly with a different model runtime. That is a separate multi-month project and
is not recommended before the four native platforms are released.

## 4. Taking it to the next level

Ordered by how much each one sets the product apart for the work it costs.

| # | Idea | Why it matters | Phase |
|---|---|---|---|
| 1 | **Perform on the tablet, finish on the computer.** Same session, no export step | No other DJ or DAW product does both ends. It is the whole pitch in one gesture | 4 |
| 2 | **Transitions you can keep.** Save a performed handover as a named move and apply it to another pair of songs; it retimes to their tempo and bars | Only possible because moves are stored as intent. Turns one good night into a personal toolkit | 5 |
| 3 | **Nothing is ever lost.** Capture is always on. "Keep the last two minutes" works at any time, and it arrives in Arrange as editable moves | Removes the record button as a source of fear. The 30-second version already exists | 5 |
| 4 | **Phone as a second surface.** With the computer running the set, the phone becomes pads, a crossfader or a stem mixer over the local network | Same engine and same screens on both ends make this cheap. It is also the easiest demo to film | 5 |
| 5 | **Stems as instruments.** Play one song's vocal over another's drums, key-locked, each stem on its own pad or fader | Cross-channel stem routing is already on the feature list; per-stem pitch through Rubber Band landed 2026-12-19 | 5 |
| 6 | **Tempo link and controllers.** Ableton Link, MIDI clock, and ready-made maps for the common controllers on top of learn mode | Without these a performer cannot put it beside other gear. Tempo link is built on the computer (section 7); MIDI clock and maps are not | 5 |
| 7 | **Stage mode.** A locked layout with large targets, no dialogs, no background work that can touch the audio, and a visible health light | Makes it dependable enough to perform with. The recording health work is the base | 5 |
| 8 | **Say what you want.** A command bar that takes plain sentences ("take the vocals out at the next drop", "line these two up") and writes the same events a hand would | Ease of use for beginners and speed for experts. Every result is an ordinary, undoable move | after 5 |
| 9 | **A mix coach.** Scores a transition and says why: keys clash, the kicks overlap for eight bars, the energy drops | Listed in the brief as tier 3. Teaches the user to get better, which keeps them | after 5 |
| 10 | **What plays next.** Suggests the next song and the bar to bring it in, from key, tempo, energy and structure, with the reason shown | Uses analysis the app already does | after 5 |
| 11 | **Pencil in Arrange.** Draw level and filter moves directly on a lane | Makes the tablet a better editing tool than the computer for some jobs | 2 or 3 |
| 12 | **A share page.** A link that plays the mix with its tracklist | Distribution for the people the product is for | 7 |

## 5. What stays unproven until measured

- Stem quality and speed on a physical phone (the simulator cannot run the model).
- Beat sync on real songs on the phone.
- Anything at all on Windows.
- Frame rate on older devices once GPU drawing exists.
- Accuracy claims in `CLAUDE.md` that rest on generated audio.

## 6. Always-on capture: design and slices

**What exists today.** "Last 60 s" saves the master as audio (`RetrospectiveRecorder`), not
as moves. Moves are stored only between Record and Stop, and a take is more than moves:
per-channel source and printed files, the master, the microphone, the send return, the
drive log for stem prints, MIDI, and a crash journal (`MainPluginProcessor_Recording.cpp`).

**Why not simply leave Record on.** About fifteen places behave differently during a
take: better stems are held back, undo is off, beat-grid moves wait, latency
compensation is frozen, the audio device cannot change. Always recording would make the
app worse all the time.

**The design.** Keep the last few minutes of moves in a rolling window with a full copy
of the state every few seconds. "Keep" cuts the window at a state copy, which gives
exactly the shape of a take (known state at sample 0, then moves), and the channel audio
is rebuilt from the songs by the same offline re-drive that stem prints use. Only sound
that cannot be rebuilt (microphone, inputs) needs a rolling audio buffer.

**One trade-off, chosen on purpose.** During a take, a move on state that is not a
parameter (seek, loop, mute) waits for the next audio block so its stamp is exact.
Outside a take it is applied at once, as it always was, so the app feels the same with
rolling on. A kept window can therefore place such a move up to one block (11.6 ms at
512 samples, 44.1 kHz) from where it sounded. A recorded take is still exact.

| Slice | What | State |
|---|---|---|
| 1 | `RollingIntentWindow.h`: the window, state copies, cuts, memory bounds | **Done.** `StemDeckRollingIntent` passes (generated events) |
| 2a | `EventDispatcher` keeps moves made outside a take in the window, stamped as in a take, applied at once (never held for a block), cleared at a take start | **Done.** `StemDeckRollingDispatch` passes and `StemDeckDispatch` still passes (generated events, hand-driven clock) |
| 2b | The processor runs a clock between takes, stores the moves, and takes a full state copy every 5 s; a cut comes back as one intent stream. Off by default | **Done.** `StemDeckRollingCapture` passes (parameter moves, no song loaded): a take with it on is the same stream as with it off, and about three minutes are held |
| 3 | A kept window becomes a take. While nothing records, a second drive log and in-memory audio lanes (`RollingAudio.h`: master, input, send return, each channel) hold what a take would have written; keeping writes the same files a take writes, then its stem prints. Replaces the planned offline re-drive: simpler, and exact | **Done.** About 54 MB per lane at 48 kHz. Not kept: MIDI notes (audio only), the hosted plug-in settings of two minutes ago (today's are used), a track channel that played a scene |
| 4 | The button, the Arrange hand-off, the phone menu | **Desktop done.** "Keep 2 min" beside Record (its icon alone in a small window), in Search, and in All tracks; the take lands in Arrange, the screen does not change, Undo brings the earlier edit back. On in the app, off in a host. `StemDeckKeepButton_1280` / `_1024` press it. **Phone written, not run:** "Keep the last two minutes" in the tools menu on devices with 6 GB or more; checked by a macOS syntax compile only. Nobody has used either by hand yet |
| 5 | Gate: a kept window and a recorded take of the same performance give the same arrangement and the same audio | **Done.** `StemDeckRollingKeep` (generated songs, 19.5 s, blend, seek, tempo change, mute): master and clean channels sample-identical, every logged move at the same sample, same blocks. Stem prints are compared with the printer's own spread: re-printing a recorded take moved by a billionth of a sample changes that generated song's drum print by up to 0.076, as much as kept against recorded (0.073). Not run on real songs, live inputs or hosted plug-ins |

## 7. Tempo link

Ableton Link 4.1.1, GPLv2-or-later, which fits this GPLv3 suite. Not in the tree:
`scripts/fetch_ableton_link.sh` gets it (34 MB on disk, headers only).

**Built, Mac and Windows app.** Tools > Timing > Tempo link, off at every start (it opens
the local network). The button shows how many other apps are there.

- **Tempo** goes both ways through the project tempo, so it is an ordinary captured move.
  Whoever moved it last sets it. Loading a first song or pressing Line up does not change
  a tempo others share.
- **Beat.** The audio thread compares the project clock with the shared beat and corrects
  it. Music never jumps: while something plays the clock glides onto the nearest beat (0.5%
  of the tempo, 4% for a big move). With nothing playing it goes straight to the same beat
  of the bar. So joining in the middle of a song lines up beats, not always bars.
- **Replay.** Each correction is an event (`clockPosition`, `clockShift`), so a take plays
  back with no link. Builds from before them refuse such a take.
- Inside a DAW the switch is off: the DAW has the tempo, and Follow the host takes it.

`StemDeckTempoLink` checks it with a real second Link app in the same process, on a private
network address so it never touches a real session.

**Not done:** two computers; a real sound card's delay against another app by ear or
microphone; a run beside Ableton Live; Windows (compiled in CI only); start and stop
together; Arrange playback following the link; MIDI clock out (a few days). **iPhone and
iPad** need LinkKit, a separate package from Ableton, and the local network permission.
