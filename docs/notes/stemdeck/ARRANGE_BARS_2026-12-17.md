# Arrange: bars, handovers, one undo. WORK IN PROGRESS

State: all code written, **never compiled, no test run, no picture looked at**.
Do not merge before the list at the end is done.

## Written
- `BarGrid.h`: bar and beat lines from the take's clock, plus curve sliding.
- Clock log: the audio thread notes (sample, beat, tempo) when the master clock stops
  being predictable; logged as `parameter_change` / `master_clock` "beat bpm". Older
  takes have no such notes, so their bar 1 is estimated from the first song's start.
- `BlocksArrangeView.h`: bar ruler with time under it, bar and beat lines, zoom buttons,
  scrollbar, handover pills, section strips, drag readout, Redo.
- Drags: block ends land on bar lines, on beats once those are visible. Cmd = free,
  Option = only this block. A handover moves by whole bars/beats from where it was;
  Shift also slides the next song and the mix after it (refused if the tempo varied).
- Handover object (`_ArrangementStems.cpp`): `handovers`, `handoverLimits`, `moveHandover`.
- `EditHistory.h`, `MainPluginEditor_Undo.cpp`: one ordered history over arrangement,
  session and grid edits. Refused while a take runs. A new take clears it.
- Sections: loudness per 4 bars of the stem prints, named by `sectionsFromEnergy`.

## One-way doors (additive, old readers ignore them)
- take log: `master_clock` in the tempo lane
- saved arrangement: master curves `clock_beat`, `clock_bpm`; clip property `handoverMoves`

## Left
1. Build `StemDeckStructureTest StemDeckBlocks StemDeckArrangementEditing StemDeckEditorRender`, fix errors.
2. `tests/stemdeck_editor_render.cpp`, `blocksArrange`: find Undo/Redo by component ID
   (`arrange-undo`, `arrange-redo`), their text now names the step. Add real mouse drags:
   edge, Cmd, handover; undo all, redo all, save, reload, compare
   `exportArrangementMixdownTo` renders; mixed undo order; undo refused in a take.
3. `tests/stemdeck_blocks.cpp`: BarGrid, slideAfter/slideBefore, sections.
4. Pictures at 1280x800, 1680x1050, 1024x630.
5. Check the estimated-bars hint: `BarGrid::isEstimated()` is not shown anywhere yet.
6. `captureDeckGridState`/`restoreDeckGridState` were put in `MainPluginProcessor_Analysis.cpp`,
   which the timing session owns: move them or agree it with that session.

## Known limits
Whole-channel lanes are not part of a handover. Stem filter, echo and pitch are baked into
the prints, so they do not move with it. Lane automation drawn by hand moves only with Shift.
