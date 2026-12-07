# OpenClaw Integration Qualification

Reviewed October 14, 2026. **Internal candidate; public release not approved.**
This qualifies the tested Auto Pitch engine and tools on Apple Silicon, not the
entire suite, Windows, Intel, ARA hosts or distribution packages. AU, VST3 and
standalone builds completed with installed-plugin copying disabled. The VST3
was validated in place; AU and standalone were not installed or host-accepted.

`qualification.json` records source, executable, runtime and reference hashes.
Build: Release/arm64, macOS deployment floor 13.3, embedded CREPE/ONNX enabled,
Rubber Band print engine, Signalsmith off, ARA off. The current binaries still
link the build machine's ONNX runtime; these are not portable release packages.

## Results

| Check | Result / scope |
|---|---|
| Core contract | PASS: state/legacy recall, deterministic Humanize, workflow reset, graph/harmony, Dynamic Key, neural/YIN hold timing, same-value UI manual-key confirmation, MIDI through bypass and WAV-write safeguards |
| AutoKey correction parity | PASS: 42 renders; worst AutoKey/twin difference 0.078983 cents |
| No-harm CTest | PASS: all four cases; checks 1-7, 9, 10 and 12; see `noharm.txt` |
| Factory/state recall | 21/21 workflows reload and reopen identically at the unchanged -120 dBFS gate; no audible sticky pairs; seven state configurations bit-identical |
| Studio rate/block safety | 28 renders, worst B3+45c error 0.03 cents; automation has no FIFO underruns; 168 moving-vibrato renders pass |
| Studio delay | Reported 3038/3173/6299/6346 samples at 44.1/48/88.2/96 kHz; noise-correlation offsets about -0.77 ms, within the existing 2 ms gate |
| Allocation regression | Zero intercepted C++ `new` allocations at the tested native/resampled rates across warm callbacks/reset; not a general malloc/system-allocation audit |
| Bypass / render | PASS: dry null, Live, smoke, loud-input ceiling; corrected wet/dry diagnostic differs by 69 samples / 1.44 ms at 48 kHz |
| VST3 validator | PASS: pluginval strictness 10 on arm64; ad-hoc VST3 and standalone signatures verify |
| Polyphonic | PASS: 117 checks / 52 processor renders; synthetic material only; [review and next gates](../../polyphonic-tuning-review-2026-10-13.md) |
| Instrument/beat and clip smoke | PASS: registered instrument workflows/source matching and arrangement-clip checks |
| Tooling / catalog | Shared workspace: 34 unit tests pass; catalog sync 51 products, 50 Hub records, 16 web entries, 12 CI matrix entries |
| Web | Eight existing responsive/portfolio checks plus six Auto Pitch/Key detail-page checks at 320/390/1440 widths pass; no broken visible images, script errors or horizontal overflow |

The focused suite configuration registers 146 non-StemDeck tests with ARA off,
including the four new cases. **The other suite tests were not rerun here.**
The 120-minute-audio soak is separate and was not run. No paid CI was started.

## Intentional Golden Update

The old strict fingerprint initially failed at 0.0100803 versus the unchanged
0.0001 tolerance. A constant-shift search alone did not explain the change.
`golden-hysteresis-forensics.txt` uses the actual candidate library with the
original fixture and only target hold toggled. With hold OFF, a -215-sample
alignment reproduces interior legacy fingerprint segments within 0.000000488.
With hold ON, the best interior residual is 0.0049513: targeting is intentionally
different. These are segment-RMS fingerprints, not samplewise waveform nulls.

The core's independent boundary-vibrato test improves from 40.8408 to 1.61316
cents, and the no-harm checks pass. The new default reference is deliberately
recorded for the target-hold/FIFO repairs, with no tolerance change. Fresh strict
residual is 0.000000492. `legacy-auto-pitch.fingerprint.gz` preserves the original
reference bytes (decompressed SHA-256
`96cf9af066d5094fde728c88ca4238f6a805840ae226632a232a6c5a6fee3e09`).
New reference line endings/trailing spaces are normalized without changing values.
This is an engineering regression baseline, not a human musicality verdict.

## Listening and Release Hold

All six cleared recordings produced Natural/Hard pairs on the frozen renderer.
They remain in the ignored `build/openclaw-auto-pitch/private-listening` folder,
outside Git and public distribution. They are byte-identical to the previous
render pass; write/safety/logging fixes did not change their audio.
`real-vocal-listening.md` contains the source hashes, coverage and unfilled scores.
Manual Chromatic, synchronous neural pitch and nearest-semitone diagnostics do
not establish AutoKey accuracy or correctness against labelled intended notes.

Still required: level-matched human listening, wider held-out confidence and
short-phrase/ambiguity calibration (the single-note onset probe can choose a key
after about 80 ms), wide/irregular vibrato work, Transpose-to-Key timing review,
named Mac/Windows DAW acceptance and ARA host tests. Windows has no successful
fresh suite qualification; the last recorded run remains failed at the older
`a00f712` candidate. Intel and supported OS coverage, corresponding-source and
license approval, portable runtime packaging, final signing/notarization or
Authenticode, clean installation/update/uninstall and download/Hub verification
remain artifact-specific gates. Older signed Modular artifacts are unchanged
and do not approve this new Auto Pitch.
