# StemDeck desktop UI preservation checklist

Latest visual pass: see `REFINED_UI_2026-09-20.md` for the graphite refinement,
native/web verification and remaining release boundaries. Keep the feature and
measurement requirements below intact in subsequent redesigns.

Use this before every UI release. A control being present in source is not proof
that it is reachable, visible, or wired in the assembled application.

## Required surfaces

| Feature | Entry point / expected behaviour | Verification |
| --- | --- | --- |
| Recording status | Perform master dock: timer, take, capture channels, disk estimate, buffer period, CPU, audio/event drops | Render idle and recording; compare with recorder counters |
| Master stems | Normal Perform dock: VOX / DRM / BAS / OTH, each with gain, mute, solo; must not require More | `master-dock` and `master-output` renderer scenarios assert all 12 controls are visible and on-screen |
| Output meters | Stereo dB scale, live integrated LUFS, limiter GR/ceiling, block RMS, peak hold | `StemDeckStemFx`, loudness gate, rendered dock |
| Monitor utilities | Mono / Dim / Mute change speakers only, not recording | `StemDeckStemFx`; manually compare captured audio |
| Master targets/filter | Dock mastering preset/depth, ceiling, master filter, Tap, Key Lock | Render and audition; presets do not guarantee a loudness result |
| FX rack scopes | Open Master header for detailed FX/routing; preserve Master / Channel / Stem target selection | Detailed-master render, then load and bypass an insert in each scope |
| Segmented deck editor | Focus a loaded deck, cycle Cues / Loop / FX / Sync / Source | Render each selected tab |
| Camelot wheel | Tools → Camelot | Camelot render and manual entry-point check |
| Source/project tempo | Project clock and focused deck Sync page both remain available | Header/Sync renders; edit grid and verify sync against project |
| Input channels | Unfocused inputs use narrow monitoring strips; selecting one opens its editor | Focused-source render scenarios |
| Library / pads | Library rows and file explorer retain deck/pad drag targets | Library and file-explorer renders; drag/drop tests |
| Replay | Navigation removes underlying Perform controls; track editing and automation survive | Arranger and rapid surface-switch renders |

## Measurement boundaries — do not erase these labels

- Current stem contribution telemetry is an **estimate from deck peaks**, not a
  measurement of four summed master buses. Its coloured contribution strip must
  remain labelled **EST. CONTRIBUTION / PRE-MASTER**. It cannot identify the cause
  of a clipped master sample. Exact per-bus energy/peak telemetry remains work.
- Master stem controls cover track-deck lanes. Do not claim that microphone,
  instrument, pad, or full-mix-only audio is automatically an isolated stem bus.
- RMS is measured over the current mono/stereo callback block before monitor processing;
  LUFS comes from the existing loudness worker. They are different measurements.
- Disk minutes budget stereo 24-bit master/mic, each channel print, and each deck
  source. This is not a guarantee of recording duration. Buffer period is not a
  zero-drop guarantee.
- Recover Audio asks for confirmation, then resets deck/output gains and EQ, clears mute/solo, centres the
  transition, and bypasses inserts. It is not merely a meter reset.

## Release procedure

1. Run affected DSP and layout contracts. Run the full release gate for a release.
2. Render Perform with `master-dock` at 1024×630, 1180×760 and 1680×1050.
3. Render `master-output` and all source/Replay/library surfaces; inspect images.
4. Audition gain/mute/solo, record with monitor dim/mute, and reopen the project.
5. Record results and any failures. An unchecked workflow is unverified, not passed.

## 2026-09-12 pass

- Passed: `StemDeckStemFx` (including pre-monitor RMS), `StemDeckLayout`,
  `StemDeckRecordingHealth`, `StemDeckArchitectureContract`.
- Renderer now checks 12 master-stem controls for visibility/bounds in normal and
  detailed views, and checks that changing the vocals gain reaches its APVTS parameter.
- Rendered Perform, Library, Mixer, Replay, master detail, recording, and focused
  source Input/Tone/FX. Inspected normal/detail, 1024×630, focused input and Replay.
- Added confirmation to Recover Audio, corrected the disk file-count estimate,
  and retained project parameter IDs and master stem index ordering.
- Follow-up engine sweep: all 39 contracts passed with ONNX enabled; all 12 surface
  renders completed again, with normal/detail and compact master layouts inspected.
- Not a full release certification: hardware listening, an installed-app session,
  exact stem-bus telemetry, and clean-machine/AU/VST3 validation remain unverified.
  See AUDIO_ENGINE_SWEEP.md for the test profile, evidence and remaining limits.

## 2026-09-17 console redesign

- Shared graphite / lime palette, flatter controls, readable non-condensed labels,
  and a persistent Perform / Arrange / Library navigation rail.
- Preserved all four normal master-dock zones and the detailed master controls.
- Arranger and mixer overlays now respect the rail inset. All twelve rendered
  surfaces passed navigation visibility/bounds gates; the renderer's Tools action
  was updated alongside its visible label.
- Removed the obsolete horizontal navigation underline animation/repaint work.
- Universal ONNX-enabled standalone build and all 39 contracts passed. Preview
  images: `build/studio-redesign-2026-09-17/`.
- This redesign build has not replaced the installed app. Native hardware audition
  and full release certification are still separate from the render/test gates.
