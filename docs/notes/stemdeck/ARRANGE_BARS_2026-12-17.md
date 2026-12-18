# Arrange: bars, handovers, one undo (2026-12-17)

Branch `songboard-arrange-bars`. All checks below ran on **generated audio** (the two
generated grooves of `StemDeckEditorRender ... arranger 0 blocks-arrange`). Nothing here
has been tried on a real song or listened to.

## What it does
- **Bar ruler** from the take's own clock: bar numbers large, time small under them, bar
  lines, beat lines once zoomed in far enough. Zoom (- + Fit) and a scrollbar.
  Clock: the audio thread notes (sample, beat, tempo) whenever the master clock stops
  being predictable; logged as `parameter_change` / `master_clock` "beat bpm".
  Takes from before this have no notes: their bar 1 is where the first song starts, and
  the ruler says "estimated" under "Bars"; with nothing selected the bottom bar says why.
- **Drags snap**: block ends land on bar lines, on beats when zoomed in. Cmd = free,
  Option = only this block. A readout shows the bar (and beat) while dragging.
- **A handover is one object** (`handovers`, `handoverLimits`, `moveHandover` in
  `_ArrangementStems.cpp`): its pill, the arrow keys or "8 bars later/earlier" move
  every stem in it together by whole bars/beats, keeping its shape and place in the bar.
  Shift also slides the next song and the mix after it (refused if the tempo varied).
- **One undo** (`EditHistory.h`, `MainPluginEditor_Undo.cpp`): one ordered list over the
  arrangement, project and beat-grid stacks. The button says what it will undo (in its
  tooltip when the name does not fit, e.g. at 1024 wide). Refused while a take runs.
  **A new take is a step of its own** ("Record take N"): undoing it brings back the
  arrangement from before, and the edits before it are still undoable; the recording
  stays in the list of takes. "Switch to take N" is a step too.
- **Sections**: loudness per 4 bars of the stem prints, named by `sectionsFromEnergy`.
- `captureDeckGridState` / `restoreDeckGridState` live in `MainPluginProcessor_GridState.cpp`
  (out of the timing session's `_Analysis.cpp`).

## Checked (`StemDeckEditorRender ... blocks-arrange`, at 1280x800, 1024x630, 1680x1050)
Real synthesized mouse drags and real button presses through the editor:
- grid is the take's own; edge drag lands on a bar, Cmd drag is free, zoomed drag lands
  on a beat; a no-op drag makes no step; the handover refuses to go before its start,
  moves 4 bars later with all 8 blocks and its shape, "8 bars later", arrow key, Shift slide.
- undo all, redo all, save, open: exported mix identical to the first export each time
  (-200 dB = bit identical).
- mixed order across arrangement, beat grid and project steps; undo refused in a take;
  a take is one step and the steps before it survive it.
- `StemDeckBlocks` (BarGrid, curve sliding), `StemDeckStructureTest`,
  `StemDeckArrangementEditing`, `StemDeckReplayHash`, `StemDeckRecordingHealth` pass.

**Old and new files, with the real old build (commit 9e6779b, built in a scratch worktree):**
- project + take written by 9e6779b, opened by this branch: exported mix byte-identical.
- project + take written by this branch (untouched, and with every edit above),
  opened by 9e6779b: exported mix byte-identical in both cases.
- the same within one build with the new fields stripped: identical.

**Old takes replay sample-identical:** this branch applied on top of `51438ae` (it applies
without conflicts) passes `StemDeckOldTakes check` on all 25 takes recorded by 239424f
(`OLD_TAKES_OK`), and the full Arrange test passes there too. On this branch alone 5 of
them fail, as they do at its base 9e6779b: the fix for them ("beat jumps keep the old
rounding") is in `6de08af`, which the branch does not have yet. Merge it after `6de08af`.

## Bugs the tests found and fixed
- Bars were counted before the first song on old takes (bar 1 landed in silence).
- An empty beat-grid step was dropped at undo time, after a song reload had made a real
  step look empty; it is now judged when the next grid edit starts.
- Undoing or redoing a project step reloads the songs, and a finished load sets the
  channel tempo from its analysis, wiping a tempo nudge. The step's grid is now put
  back over that load (only when the change is exactly the analysed tempo, so a move
  of the user's own stands). **The same reset still happens when opening a saved
  project**: a nudged tempo comes back as the analysed one. That is in
  `MainPluginProcessor_Loading.cpp` and older than this work; not changed here.

## One-way doors (additive; 9e6779b ignores them, checked above)
- take log: `master_clock` notes in the tempo lane
- saved arrangement: master curves `clock_beat`, `clock_bpm`; clip property `handoverMoves`
Caveat: a handover moved here and opened in an old build plays its level as moved (that
is in the saved curve), but its EQ/filter/echo moves (`handoverMoves`) where performed.
The exported mix in the check above was still identical because the generated take has
no such moves in the handover.

## Not checked / limits
- Real songs, listening, real hosts.
- Whole-channel lanes are not part of a handover. Stem filter, echo and pitch are baked
  into the prints, so they move with the block, not separately. Hand-drawn lane
  automation moves only with Shift.
- An estimated grid could renumber if the first song's blocks are deleted in an old take.
