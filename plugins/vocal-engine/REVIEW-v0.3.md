# Vocal Engine v0.3: critical review

Branch `feature/vocal-rack` at `340a077`, reviewed 2026-12-08. Four separate passes covered audio/DSP, state/presets, editor/UI, and Assistant/tests/build/docs. All file references point into `plugins/vocal-engine/src/` unless shown otherwise.

What the status labels mean:
- **Confirmed:** the reviewer checked it in the code and it was rechecked separately, or it was reproduced.
- **Read:** found by reading the code, with a specific failure path.
- **Plausible:** depends on host behaviour that has not been tested yet.

## Verdict

The core is good work. The audio thread does not allocate and uses only try-locks. Frames go through a correct seqlock. Delay alignment is done per slot. The FDN reverb is stable. The binary state reader is well fuzzed, all Assistant values are clamped, and the build flags are clean (no fast-math).

The weak points are at the edges:
- session migration and forward compatibility;
- what happens when objects are destroyed (editor windows, threads);
- keeping work on the 32-sample grid when a host splits blocks unevenly;
- a few classic DSP traps;
- release plumbing: the plugin is not in the catalog, and CI does not run its tests.

**It is not ready to ship.** Fix the six blockers below first.

## Fix status (2026-12-09)

Evidence: `validation/vocal-engine/2026-12-09-review-fixes-linux.md`.
- The render suite passes every check (85 → 202).
- pluginval 1.0.4 at strictness 10 passes on the Linux VST3, editor tests included.
- The catalog, CI and ctest are wired up.

The scores in the next section are the ones from before the fixes. Each finding below
names the check that now covers it.

| Finding | Status | Covered by |
|---|---|---|
| B1–B6 | Fixed | B1 save-after-migrate round trip; B2 editor closed with Save open; B3 400× prepare vs restore race; B4 300k-deep JSON/XML refused; B5 NaN/Inf/1e30 input; B6 `products.json` 5th flagship suite, `add_test`, CI job `vocal-engine-linux` |
| A1–A3 | Fixed | Block sizes 1–2048 at 44.1 and 96 kHz and 155 off-grid automation events: difference 0. Mid-chunk Space swap still fires throws |
| A4–A9 | Fixed | Layers bypass silences the returns; filter, drive and quality switches don't click; drive at unity within 0.01 dB; Space 0 is dry; bypass trim can't exceed the dry peak |
| S1–S5 | Fixed | Load with repair plus a banner; undo restores scene and A/B; sends only what differs inside gestures; every gesture is one step; host programs |
| U1–U8 | Fixed | Workers joined in 3 ms; Edit pop-up closes with the editor; Apply as B asks first; status line visible; 368 titled, focusable controls; resizable 960×540–1920×1080 with the size saved; Processors sliders; reloading the current preset |
| X1, X2 | Fixed | 35/35 Describe direction phrases; two instances keep each other's actions and choices; update at the cap |
| T1 | Fixed | The probe hooks malloc, calloc, realloc and aligned new (self-test), zero counted |
| T2 | Fixed | 44.1/96 kHz, re-prepare at a new rate, restore during processing, parser tests, mono hosts (mono→mono, mono→stereo), and all 20 Quick Actions move the resolved settings the way their descriptions say |
| Minor | Fixed | Layers sends are delayed through each slot's latency budget (Layers → Face → Space: returns 41 samples after the dry signal; a mutation run without the fix fails at 31 ms early). The audio thread sets a flag instead of calling `triggerAsyncUpdate()`, and a timer delivers it (latency change reaches the host: 99 → 171) |
| README/licence | Fixed except two | Two remain open: the root `LICENSE` is GPLv3 while this plugin is AGPLv3, and `core/` has no SPDX headers. Both are repository-wide decisions for the owner |

Work found during the fixes:
- pluginval found boolean parameters left at raw in-between values not being restored.
  That is fixed, with a regression check.
- An independent review of the fixes found that undo could deadlock or record clicks.
  - Undo is now recorded at the end of a gesture, on the message thread, and only on a change.
  - There is a deadlock check with 300 loads during 4685 drags.
- The p99 CPU spikes were real, not the VM.
  - Cause: a direct-sum YIN pitch analysis in Layers and Lock, about 2 ms every 256 samples.
  - It now uses an FFT path: 12× faster, voicing identical, pitch within 0.002 cents.
  - p99 at one instance, 48 kHz, fell from 289% to 51% of real time.
- Gestures from any thread now go through an ordered lock-free queue, so each is its own undo step.
- `PluginProcessor.cpp` was split into processor, history and state files.

### Scores after the fixes (second round)

| Category | Before | After | What still keeps it from 10 |
|---|---|---|---|
| Architecture and code design | 8 | **10** | Nothing: one lock order, a clear undo model, and state and history in their own files |
| Real-time safety | 8 | **9** | No locks, allocations or async calls on the audio thread, and the spikes are fixed. What's left at p99 is Auto Pitch's frozen Live engine. Not yet measured on real hardware |
| DSP correctness | 6 | **8** | Every audible bug found is fixed and measured. **Nobody has listened to it** |
| Determinism | 5 | **10** | Nothing |
| Session state and presets | 4 | **10** | Nothing |
| Undo, A/B, scenes | 4 | **10** | Nothing: every gesture from any thread is its own step, in order; loads drop stale gestures |
| Editor stability | 5 | **9** | Not yet opened in a real host |
| UI and UX | 6 | **8** | No user testing or design review |
| Accessibility | 2 | **7** | Not yet used with VoiceOver or NVDA |
| Assistant | 6 | **10** | Nothing: the parser direction table and all 20 Quick Action directions are checked |
| Tests | 6 | **10** | Nothing: 202 checks in ctest and CI, and the new alignment check is proven by a mutation run |
| Build and release readiness | 3 | **7** | auval and pluginval on macOS, a DAW pass, signing |
| Docs and licensing | 5 | **9** | The root licence and `core/` SPDX headers are an owner and legal decision (`LICENSING.md`) |
| **Overall** | **5.5** | **9.0** | What's left needs a person, a Mac or the owner: listening, DAW hosts, macOS validation, real-hardware CPU, a screen-reader pass, and the licence decision |

## Scorecard (out of 10)

| Category | Score | Main reasons |
|---|---|---|
| Architecture and code design | 8 | Clean rack, compiled architecture with try-lock pickup, settings pipeline. Weak spots: two locks taken in opposite orders, and undo semantics. |
| Real-time safety | 8 | No allocations, strings or locks in the hot path, and a correct seqlock. Missing: a NaN/Inf guard. Quality switch does a 2 MB memset on the audio thread. |
| DSP correctness (by code; nobody has listened yet) | 6 | Stable reverb and delays, and a good duck/realign path. Problems: Bus filters click, Drive jumps in level, bypassed Layers still feeds the sends, Space at 0 isn't dry, bypass trim can clip. |
| Determinism across host block sizes | 5 | Analyzer, pitch engine and Layers are independent of block size. Rack frames are adopted per host block, resets mid-chunk move the grid, and the oversampler snap fails on Intel. |
| Session state and presets | 4 | Well-fuzzed binary reader and exact float round-trip. But v0.2 sessions are lost after one save, any unfamiliar state is rejected silently, and deeply nested JSON can crash the host. |
| Undo, A/B, scenes | 4 | `applyPlan` is one undo step. Undo ignores the scene and A/B index, resets every parameter, and many controls never record a step. |
| Editor stability | 5 | Correct `SafePointer` use for choosers and analysis callbacks. The Save-dialog crash is confirmed, threads are detached, and the CallOutBox isn't owned. |
| UI and UX | 6 | Coherent theme, honest copy, clean Mixer and Processors panels. Assistant status is hidden, the window is fixed size, there's empty space, header boxes have no labels, and Processors sliders mislead. |
| Accessibility | 2 | No titles or descriptions, no keyboard focus on sliders, no focus outline. |
| Assistant | 6 | Every output is clamped and loading is bounded and atomic. Negation bugs, "a minor" sets the key, and instances overwrite each other's files. |
| Tests | 6 | 85 broad checks, good fuzzing, well-designed determinism and click tests. Single sample rate, stereo only, allocation probe misses `malloc`, not run in CI. |
| Build and release readiness | 3 | Clean flags, unique codes, version from CMake. Not in the catalog, no CTest or CI, no pluginval/auval, no DAW listening pass yet. |
| Docs and licensing | 5 | Licences are compatible. README has unbacked numbers, a 52-vs-50 settings mismatch and an MP3 claim. Third-party notices are missing. |
| **Overall** | **5.5** | Strong engine, but not shippable. About 6.5 once the blockers, A1–A3 and S1 are fixed; 8 or more after CI, accessibility and a DAW pass. |

Sound quality has no score, because nobody has listened in a DAW yet.

## Blockers: fix before any user sees it

| # | Issue | Where | Status |
|---|---|---|---|
| B1 | **v0.2 sessions break after one save.** Migrated scene and A/B slots have no ARCH child, but are written back labelled v3. On the next load they fail "exactly one ARCH". `setStateInformation` ignores the failure, so the plugin comes up on defaults, and the next save destroys the user's settings. The test never saves again after migrating. | `PluginProcessor.cpp:1268-1269, 1311, 1383-1393, 1278` | Confirmed |
| B2 | **Closing the editor while "Save preset" is open uses freed memory.** When the editor is destroyed, it deletes the AlertWindow. JUCE then calls the modal callback later, with result 0, and that callback runs `saveWindow.reset()` on the dead editor. | `PluginEditor.cpp:567-583` | Confirmed (JUCE `juce_ModalComponentManager.cpp:70-90, 196-208`) |
| B3 | **Locks taken in opposite orders.** `prepareToPlay` takes prepareLock then storageLock. `restoreState`, undo, redo, scene and A/B selection, and `selectModule` take storageLock then prepareLock. A host that restores state on one thread while it calls `prepareToPlay` on another will deadlock. | `PluginProcessor.cpp:236/258` vs `1386→1145`, `797→773`, `1218→1222` | Confirmed (order); Plausible (host timing) |
| B4 | **Host can crash on a deep-nested ARCH or preset.** `juce::JSON::parse` recurses once per nesting level with no limit. A 512 KB state string, or a 2 MB `.vepreset`, filled with `[` overflows the stack. The v0.1 XML path has the same problem. | `PluginProcessor.cpp:1294, 1157, 1099, 1342` | Read |
| B5 | **One NaN or Inf input sample stays in the plugin until it is reset.** Neither the input nor the output is checked. A NaN gets stuck in the gate envelope (`Dynamics.h:27`). An Inf in the FDN becomes NaN (`Reverb.h:128`). `std::clamp(NaN)` returns NaN, so the limiter doesn't stop it (`Dynamics.h:157`). | dsp/* | Read |
| B6 | **No release plumbing.** There is no `config/products.json` entry, so there is no state-recall contract and no packaging path. `VocalEngineRenderTest` is `EXCLUDE_FROM_ALL`, has no `add_test`, and isn't in CI. | `CMakeLists.txt:35-36`, root `CMakeLists.txt:419-458` | Confirmed |

## Major

### Audio / DSP
- **A1. The Linux/Intel determinism failures are now explained** (Confirmed by experiment).
  - Texture's `juce::dsp::Oversampling` runs `JUCE_SNAP_TO_ZERO` on its IIR state at the end of every `processSamplesUp/Down` call (`juce_Oversampling.cpp:373-375, 432-434`).
  - When the host splits a 32-sample chunk across two blocks, there are extra calls, so extra snaps. That changes when the decaying state hits zero. Downstream threshold and pitch decisions then grow the difference to about 2e-4.
  - The macro does nothing on ARM, which is why Apple Silicon passes. An Intel Mac would fail too.
  - With `JUCE_DSP_ENABLE_SNAP_TO_ZERO=0` all 85 checks pass with a difference of exactly 0. `processBlock` already uses `ScopedNoDenormals`, so this is a safe fix.
- **A2. Rack edits take effect per host block, not on the grid.** `readFrame()` runs once per `processBlock` (`PluginProcessor.cpp:369`). Smoothers advance with `skip(n)` per partial run (`SattariSlotRack.h:233`). Automated rack controls therefore give different output at different block sizes. Fix: adopt frames only when `phase == 0`.
- **A3. A unit reset mid-chunk moves its grid permanently.** The type-change reset (`PluginProcessor.cpp:659-663`) can land mid-chunk. Space's `gridPos` (`Space.h:121`) and Lock's Vox control (`Lock.h:113, 142-146`) then never see `gridPos == 0` again. As a result, Delay Throws never fire and Lock Vox can stay silent in hosts with variable block sizes (FL Studio, for example). Fix: reset at `phase == 0`, or derive the grid from the global `sampleCounter`. (Read)
- **A4. A bypassed Layers slot still feeds the reverb and delay.** `SlotState::process` always calls `run()`, and `LayersUnit` sets `ctx.sendsValid = true` (`VeRack.cpp:164-185`). Harmonies are gone from the direct signal but still audible in the returns.
- **A5. Bus Strip high-cut and low-cut filters click when switched in or out** (`BusStrip.h:57-67, 86-87`). This is the same "filter switched in from idle" lesson again.
- **A6. Bus Drive jumps in level when it turns on.** It goes up about +2.4 dB as drive crosses 0.001, and about +14 dB at full drive, with no gain compensation (`BusStrip.h:102-106`).
- **A7. Switching Tracking/Mix quality mid-stream clicks.**
  - `applyQuality` resets the limiter lookahead and clears 2×262k-float bypass delay lines (about 2 MB memset) on the audio thread. While bypassed, that produces silence for the length of the latency.
  - None of this goes through the duck/realign path, and the latency changes at runtime (`PluginProcessor.cpp:374-375`, `Dynamics.h:130-134`).
- **A8. Space at 0 is not dry.** The `expression*0.25*sustain` term, the corner `delaySend` offset, and a Level-2 detail of up to 0.3 all add to DelaySend whatever the Space knob says (`PluginProcessor.cpp:481-487`, `Presets.cpp:461`).
- **A9. Host bypass can clip when A/B Match is on.** `bypassTrimDb` can add up to +6 dB to the dry signal, with no limiter after it (`PluginProcessor.cpp:555, 701-702`).

### State / presets / undo
- **S1. Any state it doesn't fully recognise is rejected silently.** One unknown parameter or one missing parameter fails the whole load. So does a value outside the current range, a factory-preset index outside the current list, or a version above 3. The user gets defaults with no message, and the next save destroys the session. Adding any parameter now forces a version bump and a migration (`PluginProcessor.cpp:1301-1310, 1363-1367`).
- **S2. Undo doesn't track the scene or A/B index.** Undo after switching scene leaves the UI on scene 2 but plays scene 1. Switching back then writes scene 1 over scene 2's slot, and the redo list is cleared (`SattariRackHistory.h:68-75`).
- **S3. Undo reverts the entire parameter set,** including host automation and generic-editor edits made since the last snapshot. It also pushes about 475 parameters to the host with no gestures.
- **S4. Undo misses many controls.** These never record a step:
  - mode boxes, Quality, Key and Scale;
  - morph;
  - Smart Lock;
  - gains, Bypass and Match;
  - all Mixer controls;
  - map locks.

  As a result, one Undo reverts several unrelated edits at once (`PluginEditor.cpp:397-402, 507-513`; `EditorPanels.cpp:78-107`).
- **S5. Host program state goes stale.**
  - Loading a user preset leaves `currentPreset` on the old factory index (`PluginProcessor.cpp:988, 1113`).
  - `updateHostDisplay()` is never called.
  - Host `setCurrentProgram` wipes details, mixer and pins without asking.

### Editor / UI
- **U1. Analysis threads are detached and never joined.** If the plugin is unloaded during a long `analyseFile` read, the host can crash (`EditorPanels.cpp:727-740, 760-774`; `Assistant.cpp:789-792`). Peak memory can reach about 400 MB for a 384 kHz file. (Plausible)
- **U2. The Rack "Edit" CallOutBox isn't owned by the editor.** Its timer and attachments can outlive the editor (`PluginEditor.cpp:298`). (Plausible)
- **U3. "Apply as B" silently overwrites slot B.** It forces Match on and takes 3–4 undo steps, which contradicts the panel copy "one undo step" (`EditorPanels.cpp:702-710`).
- **U4. Assistant status messages are drawn below the visible area,** so the user never sees the "press Use voice" hint (`EditorPanels.cpp:779-837`).
- **U5. No accessibility support.**
  - No component has `setTitle` or `setDescription`.
  - Sliders can't take keyboard focus.
  - There is no focus outline.
  - The main knobs have no tooltips.
- **U6. The window is fixed at 1280×800 and can't be resized.** On a 1366×768 laptop, or at 125–150% display scaling, it doesn't fit (`PluginEditor.cpp:530`).
- **U7. Studio > Processors sliders mislead.**
  - Disabled sliders look enabled.
  - Pinned sliders only apply on mouse-up.
  - Every wheel or arrow-key step records an undo step (`EditorPanels.cpp:205-224`).
- **U8. Picking the current preset again does nothing,** so you can't reload it to undo your tweaks (`PluginEditor.cpp:564, 619`).

### Assistant
- **X1. The Describe parser gets negation wrong.**
  - "too" counts as a negating word, so "not too bright" comes out as brighter. The same goes for "don't make it too bright" (`Assistant.cpp:369-370`). Confirmed.
  - "no reverb or delay" negates only "reverb" and then adds echo.
  - "a minor tweak" sets the key to A minor (`:378-399`). Confirmed.
  - A curly apostrophe (’) stops "don’t" from negating.
- **X2. Several plugin instances overwrite each other's user files** (Quick Actions, Taste). Each instance keeps its own copy in memory and rewrites the whole file. Writes are atomic, but the last writer wins (`Assistant.cpp:539, 572, 986, 1079`).
  - Saving an action with the same first 32 characters as an existing one silently replaces it.
  - At the 64-action cap you can't update an existing action (`:579-583`; `EditorPanels.cpp:589`).

### Tests
- **T1. The allocation probe only hooks `operator new`.** It misses `malloc`, `realloc` and `calloc` (JUCE `HeapBlock` → `AudioBuffer::setSize`, `Array` growth) and aligned new. The claim "zero allocations" is therefore not proven. Hook malloc, or use `-fsanitize=realtime`.
- **T2. Coverage gaps.**
  - Only 48 kHz by default.
  - The mono `outR == nullptr` path is never run.
  - No re-prepare at a new sample rate.
  - No state restore during processing.
  - No Assistant parser tests.
  - Latency is only checked with everything bypassed.
  - Quick Actions only checks that 19 of 20 produce something, not that they move things the right way.

## Minor
- Learn My Voice:
  - capture races on re-arm and on re-prepare (`PluginProcessor.cpp:270, 639, 1234-1236`);
  - no cancel;
  - shows "Listening…" even when it isn't prepared.
- `getTailLengthSeconds()` is 10 s, but an Echo feedback of 0.95 with a 2.5 s delay rings far longer, so bounces can cut it off.
- Layers sends skip the alignment latency of the slots between Layers and Space.
- Grit and Radio/Dark filters start from stale state on a mode switch. The transition mostly masks it.
- `triggerAsyncUpdate()` is called from the audio thread. It is common practice, but it takes a lock on Linux.
- The Smart Lock Space doesn't hold the corner duck/send offsets.
- Morph Target automation shifts when the factory list changes.
- The first ~40 ms glide after a restore can break offline-render identity.
- The "now" readouts print raw floats ("8.10089").
- The overlays are 97% opaque, and the controls behind them still take Tab focus.
- Main screen layout:
  - the title is squashed;
  - ~200 px of empty space;
  - the header boxes have no labels;
  - gains have no units;
  - the "Off" bypass tick box reads as a double negative.
- Genre words that are also vocabulary entries (pop, choir, dark, vintage, …) can never select their preset.
- The TasteModel counts repeated clicks on the same comparison, and mode scores never decay.
- Custom actions can change any plugin parameter (values are still clamped).
- The user data folder is `~/Library/Sattari/Vocal Engine`, not `~/Library/Application Support/...` as documented.

## README and licence accuracy
- The README says there are "52 settings", but the `EP` enum has 50.
- The CPU figures (17.5% / 3%), the "7 MB per instance" figure and "tested with the automated host matrix" have no evidence in `validation/`.
- The README lists MP3 as supported, but `JUCE_USE_MP3AUDIOFORMAT` is off. MP3 fails on Linux even though the file chooser offers it.
- The licences are compatible: Rubber Band GPLv2-or-later can be used as GPLv3, then combined under AGPLv3.
- The paperwork is incomplete:
  - the JUCE third-party notices (FLAC, Ogg, HarfBuzz, zlib, …) are missing;
  - `LICENSE.md` credits JUCE for a reverb that is no longer used;
  - `SattariRubberBand.cmake` says "GPLv2-or-commercial";
  - the root `LICENSE` is still GPLv3;
  - `core/` has no SPDX headers.

## What is solid
- Audio thread: no heap allocation, strings or `std::function`. Only try-locks, a correct frame seqlock, and units published with release/acquire that are never destroyed. Buffer sizes are bounded by the 32-sample chunking.
- Analyzer, pitch engine, Layers subdivision and synth are all independent of block size. Only the Texture oversampler isn't (A1).
- The FDN uses a Householder matrix with damping and decay < 1. Delay feedback is clamped to 0.95 with filters in the loop.
- NaN pins are left out of the JSON. Floats round-trip exactly. The red zone is continuous at 0.85. `applyPlan` is a single undo step.
- Parameter IDs were only ever appended, so AU parameter order is stable.
- Host automation goes through APVTS attachments, with gestures around `engine.set`. Timers and paint read only atomics and snapshots.
- Assistant JSON loading caps sizes and counts and drops non-finite values. Writes are atomic.
- The UI copy is honest: it says nothing about "Say It" or cloud AI.

## Suggested fix order
1. B1, B2, B3, B4, B5. These are small, contained fixes, and each should come with a regression test.
2. A1 (one compile definition), then A2 and A3 (grid discipline). This makes the determinism test meaningful on every platform.
3. S1 (load what it can, and tell the user when it can't), S2 to S4 (undo semantics).
4. A4 to A9 (audible bugs).
5. B6 and T1/T2 (CI, catalog, a real allocation probe, coverage).
6. U1 to U8 and X1/X2. Then do the DAW listening pass and pluginval/auval on the Mac.
