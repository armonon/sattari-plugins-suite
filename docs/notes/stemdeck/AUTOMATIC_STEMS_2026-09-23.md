# Desktop automatic stem preparation

New desktop deck imports now request vocals, drums, bass, and music stems after
the original audio becomes playable. No AI Split selection is required. The
original remains selected until all four full-length stems have decoded. Cached
results are reused, and multiple decks using the same source share a job.

## Safety and resource behavior

- Inference stays on the serial background worker, with at most two ONNX CPU
  threads and intra-op spinning disabled.
- Complete sets are published between audio callbacks. Incomplete progressive
  buffers are no longer activated on decks.
- Long-file playback windows are requested at the current playhead before handoff.
- Cancellation, clearing, replacement, and manual stem imports invalidate stale
  results. Cancellation currently affects the shared queue, not only one deck.
- Decode/duration failures leave the original mix selected.
- Restored projects reuse existing stems without resetting the saved stem gains;
  they do not automatically regenerate missing stems in this pass.

## Verification performed

- Debug `StemDeckArchitectureContract`: passed.
- New CTest `StemDeckAutoStemLoad`: passed, including automatic activation,
  finite audible master output, same-source deduplication, cache reuse, corrupt
  cache fallback, late-result rejection, cancellation, and long-song buffering
  after a distant seek. Its separator copies generated audio: it tests wiring,
  not neural separation quality.
- ONNX-enabled universal Release standalone: built successfully.
- Real local 353 MB neural model smoke test: passed offline and streaming paths.
  One-second generated input took 5,176 ms for offline inference and 5,895 ms for
  streaming inference in this run. This is not a representative music benchmark.
- App bundle validation passed after embedding ONNX Runtime: ad-hoc signatures,
  helper executable, bundled models, and library paths checked.
- `git diff --check`: passed. Full release suite and hardware soak not run.

## Remaining limits

This is automatic background preparation, not instantaneous live-input
separation or demonstrated Neural Mix parity. The on-device file path currently
supports songs up to ten minutes; longer files are rejected instead of silently
truncated, with a configured external separator as an optional fallback. Corrupt
cache files are detected but not automatically repaired. Musical quality,
handoff audibility under load, and sustained hardware playback still need testing.

The browser path is unchanged. The built app is in
`build/release-today-2026-09-18/SattariStemDeck_artefacts/Release/Standalone/`.
The installed copy in Applications has not been replaced; no commit or push was
made. Existing unrelated working-tree changes were preserved.
