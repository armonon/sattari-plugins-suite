# Sattari Vocal Engine — v0.2

Vocal plugin (VST3, AU, Standalone) in the Sattari suite: six macro knobs, Tracking and Mix
modes, the Performance Map with Expression and map locks, six factory presets, undo/redo and
local Quick Actions — now on an eight-slot rack built on the suite's shared slot-rack engine
(`core/include/sattari_audio_core/rack/`, the same engine Sattari Modular runs on).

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
- Edits do not click. A swapped module fades through dry over 10 ms. A move or a latency
  change happens under a short duck (4 ms out, the rack's latency, 4 ms in). Recalls blend
  over 4 ms, and an edit that holds the engine keeps the previous settings for that block.
- State version 2 (binary, bounded reader). v0.1 sessions load into the default chain.
  Malformed state is rejected without changing anything.

![Editor](docs/editor.png)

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
state rejection, zero C++ allocations on the audio thread and click-free edits.

- `--snapshot docs/editor.png` renders the editor to an image.
- `--dump <dir>` writes reference renders; `--null <dir>` compares against renders written by
  another build (the v0.1 session null).
- `--bench [n]` measures per-callback CPU (p50/p99/max) and memory for 1 and 8 instances at 48 and 96 kHz / 64; `n` runs one configuration in a fresh process.

## Layout

| Path | What it holds |
| --- | --- |
| `src/Params.*` | The fixed parameter set the DAW sees |
| `src/Presets.*` | Knob maps, red zones and Map corners for each preset |
| `src/PluginProcessor.*` | Input, gate, the rack, output; 32-sample control updates, Map blending, state |
| `src/rack/VeRack.*` | Slot types, rack parameters, stage units and shared-module units |
| `src/dsp/` | Gate, Lock (Auto Pitch Extreme Live engine), Presence, Impact, Texture, Doubler, Space, limiter, analyser |
| `src/PluginEditor.*` | Main screen, slot strip, macro row |
| `tests/render_test.cpp` | Offline render test |

## Known limits

- Lock uses Auto Pitch's Extreme Live engine in both modes (about 2 ms, reported to the host). Mix mode does not use the Studio (Rubber Band) engine yet.
- Mono stages process the mid signal; placed after Layers or Space they leave the stereo side untouched.
- Not yet in `config/products.json`, so it is outside the release catalog and its contracts.
- Reverb is JUCE's built-in Freeverb, a placeholder.
- At 64-sample blocks Lock's analysis lands in some callbacks only, so p99 CPU is about 5x the median (17.5% vs about 3% of one core, 48 kHz). v0.1 behaves the same. Eight instances on one thread exceed real time at p99 at 64 samples.
- Memory is about 7 MB per instance at 48 kHz, against 1.6 MB for v0.1. About 3 MB of that is latency-compensation headroom, so Face or Glass Choir can be inserted live without allocating on the audio thread.
- Tested offline and with the automated host matrix; not yet listened to in Logic or Ableton.

## Licence

AGPL-3.0-or-later. See [LICENSE.md](LICENSE.md).
