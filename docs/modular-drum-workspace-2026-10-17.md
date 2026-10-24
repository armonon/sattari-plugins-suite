# Modular drum workspace — 2026-10-17

This development change completes the native Rhythm Genie editor migration into
Modular's instrument layers. It builds on the existing October consolidation;
it does not replace legacy AU/VST3 identities or change existing parameter IDs.

## User workflow

DRUMS opens a Make / Shape / Finish workspace. With no existing drum layer it
creates a reversible starting rack containing Rhythm Genie, Transient, 808,
Comp, Heat, Pulse, Peak and a wet Echo/Space return. Advanced rack reveals the
ordinary module rows and macros. The normal drum view hides those controls.

Make provides eight playable pads, a 16-step editable grid, the eight original
groove presets, style/generation/clear, swing, density, humanization, accents,
velocity, gate, pattern enable and 1/2/4-bar live overdub controls. Shift-click
selects a step without toggling it; velocity/probability editors modify it.
Shape loads or clears per-pad audio, learns MIDI/computer keys, and exposes the
original kick/snare/hat level, tune, decay and enable controls. Chop break imports
a loop into a free Chop layer. Finish exposes the actual processing parameters
as Punch, Tail, Weight, Heat, Pump and Space; compressor/limiter details remain
in Advanced rack.

## State and realtime behavior

- State version 5 accepts versions 1–4; inactive scenes and comparisons migrate
  too. Old Modular binaries cannot read v5 files.
- Grids, pad bindings, pattern enable and embedded pad PCM follow host/preset
  recall, scenes, A/B, undo/redo, layer duplication and reordering.
- Edited grids survive subsequent style/density automation. Generate explicitly
  replaces the generated lanes while retaining manually placed auxiliary lanes.
- Grid changes cross into the audio engine using a fixed-size copy and try-lock;
  the callback does not wait for UI serialization. Learned MIDI notes use that
  same guarded state; the armed target is atomic. Pad hits use the existing FIFO.
- Decoded samples are retained on the message side until voices release them.
  Failed file loads or malformed drum state leave the current rack intact.
- Existing parameter counts, IDs and ranges remain unchanged. Groove presets
  write those existing controls and add one history entry.

## Scope boundaries

This is a native workspace migration, not a legacy preset-file importer. The
standalone Rhythm Genie wrapper retains its MIDI output; Modular still does not
forward generated MIDI to hosted instruments. Live overdub recordings remain
performance memory and clear on reset/reload, matching the original engine.
Sub Conjurer and Side Chain Master remain separate Tools products; this starter
uses the existing 808 and Pulse modules for weight and pumping. Full Stack
sample-zone/capture/MPE migration remains separate work.

## Validation

The native contract suite covers grid edits under automation, groove recall,
undo/redo, MIDI and computer-key learning, embedded sample recall after source
file deletion, scene/A/B recall, independent duplicated kits, reorder, invalid
state rejection, v4 migration, audible live pads with the pattern stopped, and
unclipped drum rendering. Native screenshots cover 1120×820 and 1440×1000;
a pixel assertion distinguishes active and empty steps.

Builds and evidence are local Apple-silicon development artifacts. DAW manual
listening, Intel/Windows qualification and commercial release gates remain open.
