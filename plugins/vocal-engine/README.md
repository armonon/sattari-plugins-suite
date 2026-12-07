# Sattari Vocal Engine — v0.1

Vocal plugin (VST3, AU, Standalone) in the Sattari suite, implementing the v0.1 scope of the product concept:
six macro knobs on one fixed signal path, Tracking and Mix modes, the Performance Map with
Expression and map locks, six factory presets, snapshots A–D, undo/redo and local Quick Actions.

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
accuracy, Performance Map behaviour, map locks, reported latency and state recall.
`--snapshot docs/editor.png` renders the editor to an image.

## Layout

| Path | What it holds |
| --- | --- |
| `src/Params.*` | The fixed parameter set the DAW sees |
| `src/Presets.*` | Knob maps, red zones and Map corners for each preset |
| `src/PluginProcessor.*` | Signal path, 32-sample control updates, Performance Map blending |
| `src/dsp/` | Gate, Lock (Auto Pitch Extreme Live engine), Presence, Impact, Texture, Doubler, Space, limiter, analyser |
| `src/PluginEditor.*` | Main screen |
| `tests/render_test.cpp` | Offline render test |

## Known limits of v0.1

- Lock uses Auto Pitch's Extreme Live engine in both modes (about 2 ms, reported to the host). Mix mode does not use the Studio (Rubber Band) engine yet.
- Not yet in `config/products.json`, so it is outside the release catalog and its contracts.
- Reverb is JUCE's built-in Freeverb, a placeholder.
- CPU is about 5–7% of one Apple-silicon core per instance; the target is under 3% in Tracking mode.
- Tested only offline on synthetic signals; not yet validated in Logic or Ableton.

## Licence

AGPL-3.0-or-later. See [LICENSE.md](LICENSE.md).
