# Sattari Vocal Engine — v0.3

Vocal plugin (VST3, AU, Standalone) in the Sattari suite: six macro knobs (Impact, Lock,
Texture, Presence, Layers, Space) with modes, three levels of control, internal buses with a
mixer, smart reverb and delay, a performance-reactive engine, a preset system with morphing
and Smart Lock, and an offline Assistant — on an eight-slot rack built on the suite's shared
slot-rack engine (`core/include/sattari_audio_core/rack/`, the engine Sattari Modular runs on).

## What v0.3 adds

**Three levels of control.** Level 1 is the six knobs and their modes. Level 2 (Sound
Shaping) gives each knob four plain-language sliders (Impact: Punch, Weight, Control, Speed;
Lock: Speed, Humanize, Glide, Vox; Texture: Warmth, Grit, Crush, Blend; Presence: Body,
Clarity, Brightness, Air; Layers: Voices, Spread, Humanize, Blend; Space: Distance, Width,
Echo, Tail), centred on the preset's own voicing. Level 3 (Studio) lists every one of the 50
settings the knobs drive with its live value. Pin any of them to hold it whatever the knobs,
Expression and details do. Studio also holds the Performance view (live analysis and map
locks) and the rack.

**Layers on VoxSynth.** Layers has five modes:
- Off.
- Double: one to four voices.
- Wide: detuned, delayed, high-passed side copies that stay mono-compatible.
- Harmony: up to four in-key voices, formants preserved.
- Choir: up to twelve voices, each with its own timing drift, level wander, tone and pan, a
  distance control, and a blend with a VoxSynth tuned choir run through a vocoder modulated by
  the lead.

Lock gains a Vox mode: VoxSynth follows the corrected voice in key and is blended in through
the vocoder. Mode changes and morphs crossfade between paths.

**Internal buses and mixer.** Lead, Doubles, Wide, Harmony, Choir, Reverb, Delay and
Atmosphere each have:
- level, pan and width
- mute and solo (solo-in-place: soloing a source keeps the effect returns fed)
- low and high cut, drive and compression
- on source buses only, post-fader reverb, delay and atmosphere sends

**Space.** A new 8-line FDN reverb with diffusion, early reflections, damping and
modulation replaces the Freeverb placeholder. Around it:
- Smart Reverb ducks the reverb while you sing.
- The tempo-synced ping-pong delay is ducked under the next line.
- Delay Throws re-feed the end of each phrase into the delay, so echoes land in the gaps.
- Atmosphere is a long, dark, wide wash for drowned ad-libs.
- Distance (Depth) pushes the dry voice back.

**Performance-reactive engine.** Expression now also follows the delivery: syllable onsets
add punch, held notes open the delay, and whispered passages bring detail forward.
Map-locked knobs are never moved.

**Presets.** 18 factory presets in categories (the six from v0.2 keep their places), plus:
- Morph: blend toward a second preset. Levels crossfade, and modes switch at the midpoint
  under a short blend.
- Smart Lock: keep any of Impact, Lock, Texture, Presence, Layers, Space, Mixer or Key when
  another preset loads.
- User presets (`.vepreset`, JSON) that keep everything, including Studio pins.

**A/B with loudness matching.** The louder side is turned down to the quieter one, and
bypass is turned down to the processed level when that is quieter (never up, so bypass can't
clip), so comparisons are about sound rather than level.

**Assistant.** Everything runs on the computer; nothing is uploaded. Every suggestion is a
list of real controls with a tick box each. It applies in one undo step, or goes on side B
so you can compare it loudness-matched.
- Quick Actions: twenty built-in actions, plus your own (saved descriptions).
- Describe Your Sound: an offline parser for plain descriptions. It understands intensity
  ("a bit", "way more"), negation ("less", "not too bright", "no reverb or delay"), keys
  ("in C minor", "key of F# major"; "a minor tweak" is not a key) and genre words, and it lists
  the words it did not understand.
- Match a Reference: analyses a WAV, AIFF, FLAC, MP3 or Ogg file (first 90 s) for
  compression, tonal balance, width, reverb, pitch tightness and key, then sets the knobs to
  match.
- Learn My Voice: records 10 s through the plugin and measures range, sibilance, low-mid
  build-up, dynamics, pitch stability and key. It sets the high-pass, de-esser, mud cut,
  compression, Lock and key, and saves the voice profile.
- Learning Through Listening: "I prefer A/B" builds a running taste (which way each knob
  leans, which modes win), and "My taste" suggests a nudge in that direction.

State version 3 adds the working architecture (Studio pins and Assistant changes) to every
snapshot. v0.2 and v0.1 sessions load: their values are kept, new controls start at their
defaults and the architecture comes from the stored preset.

![Editor](docs/editor.png)

![Assistant](docs/assistant.png)

![Studio](docs/studio.png)

**New here?** Read the [user guide](docs/USER-GUIDE.md) (quick start in 2 minutes).

## Since v0.3: Lock control and the Scope

**Console UI.** The editor is laid out like a mixing desk, in charcoal, amber and cream.
Each of the six controls is a channel strip: an amber name plate, a column of lit mode
buttons, and a fader with an LED column beside it showing the live amount (where
Expression and the Map are driving it). The fader's red zone starts at 85 %. A master
section holds input and output gain with meters, the Performance Map, Expression, Morph and
Lock tuning. The header carries the Mixer, Studio, Scope and Assistant panels; the bottom bar
carries Smart Lock, Scenes and A/B, so they stay in reach over every panel.

**Simple view.** The strips open without Sound shaping. **Sound shaping ▾** adds the 24
detail controls as four small bipolar knobs per strip, centred on the preset's value. Its
button says how many are away from the preset's value, and the choice is saved with the
session. Text meets WCAG 2.1 AA contrast (lowest 5.04:1, checked by the suite, Console
surfaces included), and the suite checks that no main-screen control overlaps another in
Simple, Detailed and Assistant layouts.

**Lighter Layers.** Layers' pitch tracker and VoxSynth analyser now run only for the paths
that use them: the tracker for Wide, Harmony and Choir, the analyser for Choir. With Doubles
or Off they are idle, and the Performance view takes the sung note from Lock. On the
reference VM (Melodic Trap at 48 kHz / 64) the callback p99 fell from 41–47% to 23% of real
time, and at 96 kHz from 119% to 49%. Presets on Harmony or Choir still pay for the analysis.


**Lock tuning** (the row under the knobs):
- **MIDI.** Off: Lock follows the key and scale. Note: the voice locks to the newest MIDI note
  you hold (play a melody and the voice sings it). Chord: the notes you hold, in any octave,
  become the scale, so Lock follows the song's chords. Releasing every note falls back to the
  key and scale. Notes take effect on the 32-sample control grid, so the result is the same
  whatever block sizes the host uses. The plugin now accepts MIDI (on AU it is a music
  effect, `aumf`, so hosts can route MIDI to it).
- **Transpose**, −12 to +12 semitones after correction.
- **A4 tuning**, 415 to 466 Hz: Lock's note grid follows it, so a 432 Hz session is not pulled
  31.8 cents sharp.

Measured by the render suite (Robotic, Lock 100%): C4 held over a sung A3 comes out at
261.44 Hz (−1.2 cents); C–E–G held turns a 320 Hz note into E4 at −0.1 cents where chromatic
gives D#4; transpose +12/−5/+7 lands within 2 cents; a 432 Hz voice stays at 432 Hz with
A4 = 432 and is pulled to 440 with A4 = 440.

**The Scope** (header button): a dual-trace oscilloscope of the dry input and the output.
- The dry trace is the input delayed by the reported latency, so the two traces line up
  sample for sample. Both are (L+R)/2 in full-scale units.
- The timebase is exact (0.5 to 50 ms per division, at any sample rate). The trigger is a
  rising zero crossing located to a fraction of a sample. Each pixel column draws the min and
  max of its samples, so a one-sample peak is never lost.
- Readouts, measured from the drawn samples: pitch (YIN) with note and cents, crest factor,
  RMS in dBFS and clipping.
- **Pitch view**: the measured pitch of both traces over the last 4 s, every 10 ms, on a grid
  of the key's notes. It also shows the mean distance from the nearest key note over the last
  2 s, for the input and the output: how much Lock is tightening. Its A4 follows Lock's.

The suite checks each element against exact values: traces equal the delayed input and the
host output with zero error at both qualities; 1 kHz at 1 ms/div shows exactly 10 cycles; the
trigger lands within 0.0001 samples of the true crossing; a glide is traced within 0.1 cents;
a 230 Hz voice reads 23.0 cents off key (exact 23.04). With the full preset the output sits
0.68 samples behind the dry trace; that is the group delay of Space's Distance low-pass (the
same filter alone shifts the same clicks 0.69 samples), and every other slot is aligned to
within 0.01 samples.

![Scope](docs/scope.png)

## The rack (v0.2)

- Eight slots. The default chain is the v0.1 signal path: Lock, Presence, Impact, Texture,
  Layers, Space, then two empty slots. Each slot can be reordered, bypassed or swapped.
- Two kinds of module: the six Vocal Engine stages (ported unchanged, voiced by the knobs and
  the Map) and the shared Sattari modules of Modular's **Vocal** collection (Clean, Gate,
  De-Ess, EQ, Comp, Heat, Double, Face, Glass Choir, Space FX), each with its own controls.
- Lock is Auto Pitch's Extreme Live engine: key and scale aware, formant preservation on,
  a constant 2.06 ms (99 samples at 48 kHz) reported to the host wherever Lock sits. The
  reported latency follows the modules in the rack and stays correct when a slot is moved
  or bypassed.
- Eight macros, each with two targets and a reversible range; scenes 1–3, A/B and a
  40-step undo/redo replace the v0.1 snapshots A–D.
- Undo: each control gesture (a drag, a click, an arrow key) is one step, recorded when it
  ends and only if the value changed. Undo restores the scene and A/B side with the settings,
  and sends the host only the parameters that differ, inside gestures. A preset load, module
  swap or Assistant plan is one step. Quick edits to one Studio pin within half a second
  merge; pinning and unpinning are steps of their own.
- Edits do not click. A swapped module fades through dry over 10 ms. A move or a latency
  change happens under a short duck (4 ms out, the rack's latency, 4 ms in). Recalls blend
  over 4 ms, and an edit that holds the engine keeps the previous settings for that block.
- State version 3 (binary, bounded reader, JSON nesting limited to 16 levels). v0.2 sessions
  migrate and survive a save; v0.1 sessions load into the default chain. A session with
  unknown, missing or out-of-range settings loads what it can, and a banner says what was
  repaired. Unreadable data is refused without changing anything, and the banner says so.

## Build

From this folder (uses the suite's vendored JUCE and `core/`):

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSATTARI_COPY_PLUGINS_AFTER_BUILD=OFF
cmake --build build --target SattariVocalEngine_All VocalEngineRenderTest
```

Leave out `-DSATTARI_COPY_PLUGINS_AFTER_BUILD=OFF` to install into `~/Library/Audio/Plug-Ins` on build.
It also builds from the repository root as part of the suite.

## Test

```bash
./build/VocalEngineRenderTest_artefacts/Release/VocalEngineRenderTest
```

Renders synthetic vocal-like signals through the real processor and checks: no clipping above
−1 dBFS in every preset and mode, bit-exact output across host block sizes, pitch correction
accuracy, Performance Map behaviour, map locks, reported latency and state recall; and for the
rack: latency under reorder and bypass (impulse alignment), undo/scene/A-B recall, malformed
state rejection, zero C++ allocations on the audio thread and click-free edits. v0.3 adds:
- the harmony interval in key, choir stereo width and mono compatibility of Wide
- the reverb tail, delay throws, and mixer mute/solo semantics
- click-free morphing, Smart Lock and pins
- v3 state round trip and v0.2 migration
- Describe/Quick Action/custom-action plans and one-step undo
- taste learning, and reference analysis (pitch tightness, key, reverb, width)
- zero allocations with every new engine automated

Run it under a virtual display on Linux (`xvfb-run -a ...`): the editor tests open windows.
`VE_SNAPSHOT_DIR=<dir>` also writes the Scope's pitch view to `<dir>/scope-pitch.png`.

CI: `.github/workflows/vocal-engine.yml` builds on Linux (VST3), macOS (AU, VST3) and Windows
(VST3), runs this suite and pluginval at strictness 10 (AU too) on every push that touches the
plugin, on any branch.

Options:
- `--snapshot docs/editor.png [scale] [Mixer|Studio|Scope|Assistant]` renders the editor (optionally with a panel open) to an image.
- `--dump <dir>` writes reference renders; `--null <dir>` compares against renders written by
  another build (the v0.1 session null).
- `--bench [n]` measures per-callback CPU (p50/p99/max) and memory for 1 and 8 instances at 48 and 96 kHz / 64; `n` runs one configuration in a fresh process. `VE_BENCH_EMPTY=0,4` empties those rack slots first, to see what each module costs.

## Layout

| Path | What it holds |
| --- | --- |
| `src/Params.*` | The fixed parameter set the DAW sees (knobs, modes, details, buses, Smart Lock, morph) |
| `src/Presets.*` | Setting metadata, knob maps with mode masks, red zones, Map corners, details, the 18 factory presets, JSON |
| `src/Assistant.*` | Quick Actions, Describe, reference and voice analysis, voice profiles, taste model (offline) |
| `src/PluginProcessor.*` | Input, gate, the rack, output; 32-sample control updates, Map blending, presets |
| `src/PluginHistory.cpp` | Undo/redo, recording of user gestures from any thread, scenes and A/B |
| `src/PluginState.cpp` | Saving and loading sessions: binary format, repair, migration, load reports |
| `src/rack/VeRack.*` | Slot types, rack parameters, stage units and shared-module units |
| `src/dsp/` | Gate, Lock (Extreme Live engine + VoxSynth Vox mode), Presence, Impact, Texture, Layers (doubles, wide, harmony, VoxSynth choir), bus strip, FDN reverb, Space (delay, throws, atmosphere), limiter, analyser |
| `src/PluginEditor.*` | Console look (palette, faders, mode buttons), channel strips, master section, header and bottom bar |
| `src/EditorPanels.*` | Mixer, Studio (Processors, Performance, Rack) and the Assistant panel |
| `src/Scope.h`, `src/ScopePanel.*` | Scope capture (lock-free, sample-aligned), timebase, trigger, readouts, pitch trail; the panel |
| `src/LockMidi.h` | Held MIDI notes for Lock's Note and Chord modes (grid-timed, allocation-free) |
| `tests/render_test.cpp`, `tests/suite_*.inc` | Offline render test and its suites (state, DSP, Assistant, UI, merge, Scope, Lock) |

## Known limits

- Lock uses Auto Pitch's Extreme Live engine in both modes (about 2 ms, reported to the host). Mix mode does not use the Studio (Rubber Band) engine yet.
- Mono stages process the mid signal; placed after Layers or Space they leave the stereo side untouched.
- The Assistant is local and rule-based. "Say It" (voice input) and any cloud model are not included.
- Studio pins and corner offsets are edited per setting; there is no editor yet for the Performance Map corners or for a preset's knob curves.
- Harmony and choir voices follow the key and scale controls; in Chromatic they use a major-scale interval set.
- CPU and memory (`--bench`, 64-sample blocks) have only been measured on a 4-vCPU cloud VM
  (Linux, Intel Xeon 2.1 GHz; its own timing jitter is small, p99 1.4x the median on a
  fixed workload). One instance at 48 kHz (Melodic Trap, Layers on Double): median 7.8% of
  real time, p99 23%, worst 127%; before Layers' analysis was gated, median 10.5%, p99 51%.
  The earlier spikes (p99 289%) came from a pitch analysis in Layers and Lock that ran a
  direct O(N x lag) sum every 256 samples; it now uses an FFT (12x faster, same results to
  0.002 cents). What remains at p99 is mostly Auto Pitch's Live engine (Lock, and Layers'
  harmony tracker), which is frozen with Auto Pitch. At 96 kHz one instance now reaches p99
  49%; eight instances at 48 kHz (p99 252%) still do not run in real time on that VM. Real-hardware
  numbers (Apple Silicon, a desktop x86) are still to be measured.
- Memory on that VM (resident set growth): about 16.5 MB per instance at 48 kHz and 21.6 MB at
  96 kHz, of which about 3 MB at construction. Most of it is latency-compensation headroom
  (each slot can take a module of up to 16384 samples, and the Layers sends are delayed
  through the same budgets), so modules can be inserted live without allocating on the
  audio thread.
- Tested offline (the render suite) and with pluginval 1.0.4 at strictness 10 on the Linux
  VST3 (passes, editor tests included). The new CI workflow runs the same on macOS (AU and
  VST3) and Windows; until it has passed there, those platforms are unverified. Not yet tested
  in any DAW and not yet listened to. Release stays blocked on those.
- The Scope's pitch view starts with the audio the capture still holds (2.7 s at 48 kHz) and
  fills to 4 s from then on. In Chord mode it marks the key's notes, not the held chord.
- Lock MIDI follows the newest note (Note) or every held note (Chord); velocity, pitch bend
  and MIDI channel are ignored.

## Licence

AGPL-3.0-or-later. See [LICENSE.md](LICENSE.md).
