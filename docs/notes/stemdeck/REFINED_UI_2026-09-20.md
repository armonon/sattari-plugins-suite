# Graphite UI refinement — 2026-09-20

Follow-up to the modern console pass. The aim is a calmer, more intentional
professional interface, not an Apple-branded product or another engine rewrite.

## Changes

- Neutral graphite material ramp, shared with the web console and token reference.
- Quiet utility buttons, one clear primary transport, neutral idle Record with a
  red glyph, and a filled red recording state. Keyboard focus remains explicit.
- Centered top transport icon/label groups; matte knobs and flat neutral fader caps.
- Selected navigation uses a single material fill rather than a border plus stripe.
- Expanded deck Play/Cue now precede the waveform, matching the browser sequence.
- Compact EQ knobs no longer lose most of their visible height to duplicate padding.
- Master stem gain/mute/solo and health remain in the persistent four-zone dock;
  coloured cell outlines are removed. Pre-master contribution disclaimer is retained.
- Sentence-case coach and output labels; less nested framing and brighter neutral text.

No parameter IDs, gain ranges, DSP, project schema, recorder or plugin routing changed.
No additional timers, dependencies, animated blur or background effects were added.

## Verification

Native Standalone and renderer rebuilt in `build/release-today-2026-09-18`.
Render evidence is in `build/refined-ui-2026-09-20` (12 scenarios).
The renderer now asserts visible expanded-deck Play/Cue controls precede their
waveform and do not overlap each other, in addition to the existing global
transport, navigation, master-stem wiring and bounds checks.

Targeted native contracts: Layout, ArchitectureContract and ArrangementEditing.
Browser page integration suite: 9 tests passed, including restored master processing,
arrangement clip editing/automation, tempo edits and workspace navigation.
Browser type-check and production build passed. Text assertions were updated for
the intentional sentence-case wording; no behavioural assertions were removed.

This is a UI qualification pass, not full release qualification. No new browser
interaction/visual QA was performed in this follow-up. Native compact/Perform,
arrangement and library renders were visually inspected. AU/VST3, hardware audio,
long-session performance and clean-machine release checks remain separate gates.
The installed application and public website were not replaced or deployed.
