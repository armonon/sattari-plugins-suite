# StemDeck iPhone convergence audit

Date: 2026-11-05  
Branch: `codex/iphone-studio`  
Baseline commit: `7ca3fdd` (`Integrate progressive native stems into the main app`)

## Conclusion

The current StemDeck iPhone source has one connected production workflow for importing, performing, recording, editing, arranging, mixing, saving and exporting. The strongest implementation from the advanced StemDeck source tree is present in the current tree. Older one-off scaffolds were either superseded by working implementations or intentionally excluded when they were less complete.

This conclusion is based on source comparison plus executable workflow tests on macOS. It is not yet a physical-iPhone performance qualification.

## Verified product chain

| Product job | Verified behavior |
| --- | --- |
| Import and library | Durable Bounce library, metadata, favorites, crates, queue, search and app-container relocation |
| Stem performance | Progressive native Core ML separation publishes drums, bass, vocals and other together; Original/Stems switching is captured and replayable |
| Live performance | Deck playback, stem gain/mute/solo, cues, loops, sync, pads, scenes, quantized live looper, MIDI mapping and retrospective capture |
| Vocal/input recording | Actual multi-source recording, dry microphone safety file, separately processed/armed vocal print and performed master |
| Recording safety | Sample-aligned variable callbacks, explicit overflow faults, silence insertion for missed blocks, force-quit recovery checkpoints and device-change finalization |
| Editing | Non-destructive move, split, trim, gain, fades, duplicate, copy/paste, delete and undo/redo |
| Arrangement | Multiple lanes, performed automation, master automation, takes, loop-region comping and editable MIDI phrases |
| Mix and render | Sample-accurate automation, captured master processing applied once, async offline render and audible effect tails |
| Save and exchange | Project snapshots, portable `.stemdeck` packages, 24-bit WAV mix, aligned floating-point tracks and Ableton Live 12 ZIP |

## Historical source convergence

The current tree contains all source filenames from the previously selected advanced candidate, `/Users/lillypad/Projects/StemDeck copy`.

The older iOS donor had three unique files that are now superseded:

- `MobileAudioImport.h` and `AudioDecodeBudget.h`: replaced by the durable Bounce import path and disk-backed long-audio streaming instead of a whole-file decode cap.
- `TempoMap.h`: replaced by session/arrangement tempo automation and the canonical `bpmAtBeat` model.

The older desktop trees also exposed `PluginHostManager`, but that implementation explicitly stopped at discovery/instantiation and did not connect plug-ins to the audio graph. The current desktop implementation uses `HostGraph` and `PluginSandboxClient` for routed processing, safety and quarantine. Third-party desktop plug-ins are deliberately not compiled into the iPhone app.

An uncommitted historical branch contains a 16-step pad-pattern experiment. It was not merged because it uses a desktop popup UI, lacks canonical event-stream replay and has no dedicated behavioral tests. The current tested, quantized `LiveLooper` is the stronger mobile performance implementation. This is an intentional selection, not an overlooked file.

## Executable evidence

The following production-path executables passed on 2026-11-05:

- `StemDeckMobileWorkflow`: playback, split, level, undo and WAV workflow.
- `StemDeckMobileArrangementContract`: real multi-source capture through editor, takes, comping, automation, rendered mix, aligned tracks and Ableton exchange; 0 failures.
- `StemDeckRecordingHealth`: recording recovery, exact timing, dry/source/channel alignment, retrospective capture, scenes, MIDI and intent-stream persistence; `RECORDING_HEALTH_OK`.
- `StemDeckMobileVoiceFx`: dry safety, processed vocal lane, compressor/effects persistence and phone touch targets; 0 failures.
- `StemDeckPerformanceReuse`: Original/Stems replay, phrase-to-pad, scenes, MIDI editing and tail-preserving export.
- `StemDeckMobileLibraryCarryover`: Bounce organization, portable project relocation and Ableton export; 0 failures.

Native separation performance evidence is recorded in `docs/iphone/qa-native-coreml-2026-11-05.txt`: warmed uncached import reached all four stems in 0.874 seconds; cached fresh-launch restoration took 0.659 seconds; the measured runs reported zero xruns.

## Remaining release gates

These are qualification tasks, not disconnected feature paths:

1. Run the same workflows on a connected target iPhone and record thermals, memory pressure, route changes and sustained separation latency.
2. Grade stem leakage and artifacts on a representative DJ-track corpus; speed alone does not establish perceptual quality.
3. Stress simultaneous separation/loading across the intended maximum number of decks.
4. Complete accessibility, interruption, Bluetooth/AirPlay and background/foreground acceptance passes on device.

