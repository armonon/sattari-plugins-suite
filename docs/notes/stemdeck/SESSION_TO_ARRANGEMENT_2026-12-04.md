# Session → Arrangement capture (2026-12-04)

Goal (Ableton-style): perform in the Session grid while a take is being
captured, and the take comes back in the Arranger as one region per clip launch.

## The gap

A channel played from the Session grid never moves its own Play control. The
clip launcher drives the deck directly. The arranger cut its regions only from
Play-control edges (`play_start` / `play_stop` / `cue_jump`). So a take
performed entirely from the Session grid came back with **empty lanes**: the
audio was in the channel print, but no region pointed at it.

The intent stream (`sessionClipLaunch` and friends) already replayed
sample-identically. Only the arranger rendering was missing.

## What changed

1. **The launcher reports every boundary.** `SessionClipLauncher::Fire` gains a
   `release` kind (Session handed the channel back), alongside launch and stop.
   The processor needs no action for it.
2. **Audio thread to capture log, lock-free.**
   - While a take is captured, each fire is written as a POD record
     `{sample, slot, scene, kind}` to an SPSC ring. The sample is the fire's
     exact sample, `blockRecordingStart + offset`.
   - The message thread drains the ring (`drainSessionCaptureLog`, from
     deferred actions and at stop) into performance events: `clip_launch`
     (with the clip name), `clip_stop` and `clip_release`.
   - Nothing is allocated on the audio thread.
3. **Clips already playing when the take starts** are logged as a `clip_launch`
   at sample 0. This is read under the callback lock, so no fire slips between
   the snapshot and the gate opening.
4. **The recorder sorts events by sample before building.** Events drained from
   rings (Session fires, musical scene launches) arrive late. The sort is
   stable, so events at the same sample keep their logged order.
   - This also fixes the pre-existing late `scene_launch` events.
5. **The arranger asks the same question as the processor: who drives the
   channel?**
   - While Session owns a channel, the clip decides whether it is audible.
     Otherwise the Play control decides.
   - Every launch is a boundary, even when the channel is already playing.
   - A Play edge hands the channel back.
   - Regions carry `type: "session_clip"`, `sessionScene`, and `label` (the
     clip's name). The arranger shows the label instead of the filename.
6. **Launcher fix found by the new test.**
   - The bug: after the last clip stopped, the internal clock froze a fraction
     past the bar, so the next launch waited for the *following* bar. That is
     almost a full bar of silence (2 s at 120 BPM) after pressing a clip.
   - The fix: a launch made while the clock was idle now fires immediately.
     While anything keeps the clock running, launches still quantize.

## Evidence

`StemDeckSessionClips` Part D runs a real processor and a real capture:

- Launch A, switch to B on the bar, stop on the bar, relaunch A from the idle
  clock, then press the channel's Play button.
- Deferred actions are serviced only every 64 blocks, so Session events reach
  the log late and out of order.
- It checks for four regions (A, B, A, then a plain song region) with the right
  names and types.
- It checks that A → B is a cut with no gap, and that the switch and the stop
  land on the bar.
- It checks the relaunch is immediate and the last region runs to the end of the
  take.
- It checks the channel print is audible inside the regions and silent (0.0 RMS)
  in the stopped gap.

Part A covers the idle-clock launch. Part C (intent replay is sample-identical)
still passes.

**Synthetic material only:** a generated 126 BPM click/tone track. This proves
the boundaries, the timing and that regions line up with the print. It says
nothing about how the result sounds on real music.

## Follow-up (2026-12-05)

7. **The idle-clock launch now lands on the grid.**
   - If the paused clock is within a quarter beat past a bar, the launch is
     placed on that bar. The deck enters the clip that far in (the seek moves
     forward instead of back).
   - Paused deeper into a bar, the clip starts at its beginning, at once.
   - Measured on the real processor: the relaunch is phase-locked, with an
     offset of 0.043 beats. That is the same offset as an ordinary quantized
     launch in Part B.
8. **Loop regions extend by repeating their last cycle** (`LoopExtension.h`).
   - Capture records each grid-locked loop's cycle length (`loopPeriodSeconds`
     on the region). That needs at least one whole performed cycle.
   - Dragging the region's end past what was performed previews the repeats
     dimmed, with dashed seams.
   - On release, a file is written containing the region followed by its final
     cycle repeated, and the region switches to that file. Undo restores the
     original.
   - Repeats are read at exact fractional positions, so a cycle that isn't a
     whole number of samples does not drift.
   - Saved with the project (`loopPeriod` / `loopRecStart` / `loopRecEnd`).
9. **Offline capture no longer drops audio (a bug that predated this work).**
   - The capture taps drop a block when their 128-block buffer is full, and pad
     the gap with silence. That is right in real time.
   - In an offline bounce (a DAW rendering faster than real time) the same
     behaviour punched silent holes into every captured channel recording.
   - When the host reports offline rendering (`setNonRealtime`), the taps now
     wait for the disk thread instead. The wait is bounded at 30 s.
   - Found because Part D's recording changed from run to run (the relaunched
     clip measured 0.0 to 0.077 RMS); it is now identical every run.
10. **Channels that never played no longer show a full-length silent region**
    in the Arranger. Input and instrument lanes still get one.

Evidence added:

- Part A: an idle-clock launch is placed on the bar.
- Part D:
  - The relaunch is phase-locked to the grid.
  - Regions carry their cycle length.
  - Extending clip A by three cycles on the real recording matches region and
    repeats sample for sample (24-bit), with no click at the seam.
- Part E: a cycle of 4410.37 samples, repeated 40 times, stays in phase. A
  half-sample drift per cycle would have shown as 0.1+ error by the end; the
  measured error is below 1e-5.
- `StemDeckEditorRender ... arranger 0 session-take[-drag|-extend]` records a
  real Session take, loads it through the app's own post-capture function, and
  photographs the Arranger. It was checked at 1680×1050 and 1280×800: named
  regions cut on the bar, the stopped gap left empty, the drag preview, and the
  extended region.

## Still open

- **Only grid-locked loop regions extend.** One-shot and song regions still
  expose the recording's neighbouring audio when dragged longer. Knob moves
  made during a loop's final performed cycle repeat with it.
  - The full fix is re-rendering the channel offline from the edited recorded
    performance. That is the Tier-1 "drag a stem lane longer" feature: a
    subsystem of its own (wait for track loads and stems, render, swap the
    file, undo), weeks rather than days.
- **Loops of less than one whole performed cycle cannot extend.** There is no
  complete cycle to repeat.
- **The wait in offline mode is bounded at 30 s per block.** A dead disk
  thread still drops audio rather than hanging the host forever.
