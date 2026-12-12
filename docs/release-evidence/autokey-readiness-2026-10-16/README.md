# AutoKey acquisition and source-isolation candidate

October 16, 2026. **Internal candidate; public release remains on hold.**

## OpenClaw baseline retained

This work starts from the selectively integrated OpenClaw repairs, not the older
unfixed AutoKey. See the [archive](../../../validation/openclaw/README.md) and
[accuracy rounds](../../../validation/openclaw/accuracy-20260929/validation/accuracy_20260923/README.md).
Temperley for sung fundamentals, 15-second memory, the 0.10 margin, explicit
manual-key intent, Chromatic fallback and full fallback correction strength remain.
The rejected longer-memory, looser-gate, look-ahead and vibrato-centre experiments
were not imported. Sattari Key's newer Dynamic Follow implementation is unchanged.

OpenClaw Round 10 already fixed the large fallback-strength loss. Round 11 found
that general coverage needs a better raw estimator, not persistence or memory
tricks. Round 12 exposed short lead-vocal uncertainty; Round 14 exposed modulation
lag. The changes here address narrower reproducible defects, not those whole tasks.

## Reproduced defects and changes

1. A single B3+45-cent tone briefly selected E minor at approximately 53 ms. Eleven
   of twelve transpositions falsely accepted a key at 43–64 ms. These are transient
   decisions that a final-verdict-only check misses. Vocal acceptance now requires
   three pitch classes each carrying at least 5% of the weighted histogram. Fewer
   classes produce No Result, preserving the selected manual/Chromatic fallback.
   This is a conservative candidate evidence floor, **not an empirically calibrated
   real-singer accuracy claim**. It may reduce valid-key coverage on sparse melodies.
2. Full-mix fallback used the vocal profile and shared its differently scaled
   histogram. Changing the vocal benchmark profile changed 352 sidechain blocks
   in the four-second fixture. Chroma now has separate history and uses Aarden;
   only the full-mix path may consume the full-mix worker's result. File scans,
   Key Maps and externally followed session keys retain their precedence.
3. The current AutoPitchBench silently ignored OpenClaw's `--auto-key` and
   `--manual-key-untouched` options. Both now work, `--nonrealtime` is supported,
   metadata records the actual mode/manual intent, and traces include detected
   mode, accepted confidence and effective correction root/scale. Unknown or
   incomplete options and invalid block sizes fail instead of yielding a misleading
   successful run. Other archived CLI flags are **not** silently emulated: adapt
   their callers explicitly or the benchmark rejects them.

## Verification and boundaries

The synthetic acquisition runner is
`scripts/qualify_autokey_acquisition.py`. It exercises twelve exact tones, twelve
detuned tones and twelve transpositions of the existing clean-major-melody
fixture, plus CLI rejection and actual AutoKey-mode assertions. The baseline
passes 25/36; the candidate passes **36/36**, retaining all twelve positive melody
decisions and eliminating the eleven false tone acceptances. These generated
fixtures do not estimate population accuracy or reproduce OpenClaw's singer set.
The baseline executable was frozen after repairing the benchmark flags/trace
fields but before changing production AutoKey; both sides actually enable AutoKey.

The focused native inventory passes 9/9: Auto Pitch core, the acquisition/source
test, Sattari Key estimator and six Key smoke cases. The core includes correction
strength parity, explicit/untouched/legacy state behavior and Dynamic Key handoff.
The source test covers detuned acquisition at 44.1/48 kHz, 64/512 buffers, Studio
and Live, plus full-mix profile isolation. Additional source-return verification
and focused no-harm results are recorded in the accompanying logs.
The focused no-harm run passes checks 1, 3 and 12: 14/14 state renders are
bit-identical, below-gate AutoKey toggles preserve output, all six AutoKey-off
parameter-touch cases are identical, and intercepted C++ allocations remain zero
in the tested warm callbacks/reset cases. This is not a general allocator audit,
CPU qualification, the full no-harm matrix, or the two-hour soak. All 34 existing
Python release-tool tests also pass.

All six existing cleared real-vocal clips were rendered before/after with the
same benchmark settings. **AutoKey-off/manual Chromatic WAVs are byte-identical
for all six.** AutoKey-on output differs on three clips. None of these clips has
the independently labelled key/intent needed to score those differences as
improvements; they need listening. Per-block key snapshots also miss changes
inside a callback, so identical block summaries do not prove identical audio.
Private input audio, traces containing local paths and rendered WAVs stay under
ignored `build/autokey-release-20261016/`; only metrics/hashes are retained here.

The archived OpenClaw manifest points to `/Users/agentsattari/...` on the other
Mac. This machine has none of the labelled solo-vocal Apple Loops selected by
that script and no `~/datasets` directory. No historical accuracy percentage has
been presented as a fresh pass. Re-run the original song/singer splits on their
original audio before promoting this evidence floor to a public release.

## Next release gates

### Additional local qualification and listening kit

The three changed clips now have a private listening kit at
`build/autokey-release-20261016/listening/index.html`. It provides synchronized
before/after switching and eight-second focus excerpts, with before then 0.75
seconds of silence then after in each `-AB.wav`. Full renders are independently
level-matched with constant gain, preserving timing and dynamics. Pair RMS
differences are below 0.000012 dB and no samples clip; see
`listening-verification.json`. These are listening candidates, not scored wins.

Fresh Release builds of both products' AU, VST3 and standalone wrappers passed.
All six staged bundles contain arm64 and x86_64 slices, pass strict ad-hoc
signature verification and have no dependency links to user or Homebrew paths.
Auto Pitch's pinned ONNX runtime is embedded in each staged wrapper. The binary
hashes are in `staged-macos-manifest.json`; full staging logs and corresponding
source hashes remain under `build/autokey-release-20261016/staged-macos/Evidence`.
These are local ad-hoc candidates, not Developer-ID-signed or notarized releases.

All four strictness-10 pluginval runs passed: both VST3 products on native arm64
and x86_64 under Rosetta. See the four pluginval logs and
`pluginval-results.json`. Both ARA SDK contracts also passed (`ara-contracts.log`).
Rosetta validation is not physical Intel testing, and SDK contracts are not DAW
ARA acceptance. AU host validation, actual DAW workflows and long-session checks
remain outstanding.

The older Auto Pitch tester packager no longer requires or instructs installation
of the rejected external neural key models. It now audits the embedded CREPE
model against its distribution record and includes that provenance in the kit.
Shell syntax, the strict embedded-model audit and all 34 Python tooling tests
pass. A full tester-package run remains subject to its existing source guard;
the currently dirty workspace has not been promoted to a distributable package.

### Remaining gates

- Restore OpenClaw CSD/vocadito/Apple-Loops dev and held-out inputs, preserving
  splits. Score correct-set time, wrong-set time, abstention, modulation recovery,
  correction accuracy and tails; do not optimize against the held-out set.
- Listen to the changed AutoKey-on vocals and expand short-phrase, sparse melody,
  sustained-note, wide-vibrato and real modulation coverage.
- Qualify portable final AU/VST3 bundles, supported hosts/architectures, ARA where
  promised, long sessions, install/update/uninstall, signing and notarization.
- Retain the repository's outstanding licensing and distribution gates.

The initial acquisition work did not install plugins. Subsequent local DAW
qualification temporarily installed the two staged AUs with backups, then
restored and hash-verified the original installed bundles. No public release,
Developer ID signing, pricing, Hub-feed or storefront change was made.

## DAW follow-up: October 16

Native Logic Pro 12.0 (6584), macOS 26.5.1, 48 kHz, 512-sample device buffer,
Large process buffer. Temporary output was BlackHole 2ch and input was None;
the existing Ableton session was left alone. After testing, Logic was closed,
speaker output and the original 64-sample buffer were restored. The unavailable
iPhone input could not be selected again and remains None.

Both staged AUs passed auval on arm64 and x86_64/Rosetta. Installed copies were
verified byte-for-byte against the staged bundles before testing. Auto Pitch
loaded on a mono vocal track and Sattari Key on the stereo output. Loop playback,
editor opening, project save/close/reopen and both offline and realtime 82-second
WAV bounces completed. AutoKey enabled, retune speed 0.85, amount 1.00 and humanize
0.00 were visibly retained after reopening. This is a focused host smoke check,
not the complete host matrix or a human listening approval.

**Render parity failed.** The two Logic bounces differ at -15.19 dBFS RMS with
normalization off. A twelve-second source excerpt reproduces buffer dependence
in the headless benchmark: 512 vs 1024 differs at -19.28 dBFS with AutoKey off
and -18.47 dBFS with it on. At either fixed block size, realtime/offline flags
produce sample-identical output. This isolates a callback-size dependence
independent of the new AutoKey gate; it does not by itself prove that this is
the only cause of the Logic difference. The default neural-pitch-disabled lane
was tested. Current tuning analyzes a callback before rendering it, so its last
pitch frame controls that callback; fixing this requires careful control-timing
work and timeline/MIDI/latency regressions, not a confidence-threshold tweak.

Run the new reproducible failing gate with cleared private audio:

```sh
python3 scripts/qualify_autopitch_render_parity.py \
  --bench build/local/plugins/auto-pitch/AutoPitchBench \
  --input /absolute/path/to/cleared-vocal.wav \
  --output-dir build/new-render-parity-run
```

The gate retains WAVs/traces, validates benchmark modes, compares sample layout,
rejects silent evidence and exits nonzero when the -60 dBFS threshold fails.
Its four regression tests bring the release-tool total to 38 passing tests.

Native Logic's Auto Pitch (ARA) menu entry did not bind the source reader, even
after transport initialization: Scan DAW clip showed the unbound-extension
message. This remains **unverified/blocked**, not an ARA host pass. The passing
SDK contracts do not override this observation.
Apple's [compatibility guidance](https://support.apple.com/en-gb/102082) requires
Logic to run under Rosetta for third-party ARA. The installed Creator Studio
executable contains only arm64 (`lipo -archs`), so it cannot run that configuration.
Do not promise native Logic ARA support based on the SDK contracts or menu entry.
Qualification needs a host/version that actually binds the extension; live input
and file scanning are the fallback workflows for this machine's Logic.

Soak-tool safeguards now reject malformed/out-of-range sample rates, fail the
memory-growth gate if process memory could not be measured, bound the diagnostic
key-name lookup, and label sub-20-minute runs as insufficient for memory/CPU
qualification. Eight invalid rates were rejected and a valid short 44.1 kHz
diagnostic correctly reported that limitation. These changes affect the test
harness only; the staged plugin DSP and listening clips are unchanged.

The benchmark parser now also rejects malformed/non-finite/out-of-range numeric
values and unknown root, scale or intent-mode names rather than throwing an
exception or silently selecting a different test configuration. The acquisition
runner includes 15 invalid-option cases and requires an orderly error exit.

Extreme Transpose-to-Key alignment remains an independent limitation: octave
shifts measured approximately +26 ms at 44.1 kHz and +19/-17 ms at 48 kHz relative
to reported latency. The transpose FIFO/headroom check deliberately reports this
without gating it. Its FIFO pass must not be read as a transposition timing pass.

### Completed stress coverage

The focused host-contract harness passed checks 2, 4, 6, 7, 10 and 11:
21 preset reloads and state round trips, rapid automation, latency-compensated
bypass/re-engagement, mono/stereo equivalence, ordinary correction delay truth,
and transpose FIFO headroom. See `host-contracts.log` for the explicit timing
exception above. The rate/block matrix passed 28 synthetic runs; moving-vibrato
integrity passed 168 renders (`rate-vibrato-contracts.log`). These are correctness
checks, not a blanket realtime CPU qualification.

The 44.1 kHz / 512-sample accelerated soak passed 20 minutes of audio in 304
seconds: all output finite, no latency changes, zero FIFO underruns/fail-safe
primes, physical footprint 47.0 -> 47.0 MB, RSS growth 0.0 MB, and last/first
ten-minute callback-time ratio 1.40 (limit 1.5). This measures audio duration,
not 20 minutes of elapsed DAW playback. See `soak-44k1-20min.log`.

After parser hardening, all 36 acquisition fixtures and all 15 invalid-option
cases passed again (`acquisition-tool-hardening.json`). Production source hashes
still match the staged bundles (`production-source-consistency.json`).

**The two-hour 48 kHz Auto Pitch soak failed.** It processed 120 minutes of audio
in 1,942 seconds with finite output, unchanged reported latency and stable
physical footprint (49.9 -> 50.0 MB), but recorded **232 FIFO underrun samples**.
See `soak-48k.log`. Its old final summary text incorrectly said "no FIFO underrun"
even on failure; the explicit counter and FAIL verdict are authoritative. The
harness now prints the actual count in its summary and timestamps each new
underrun for reproduction. This failure is not waived by the passing 44.1 kHz
run or shorter headroom checks.

Sattari Key's dedicated `SongKeyRender --soak-minutes 120` passed: 120 minutes
of synthetic audio in 31.1 seconds, both audio channels bit-identical to input,
72,000 forced analysis ticks alongside the live production worker, and physical
footprint 7.08 -> 7.28 MB. The fixture modulates every five minutes and includes
five seconds of silence per minute. Valid decision snapshots establish that
analysis ran, not musical accuracy. The harness isolates its session bus, fails
missing memory measurements, and rejects durations outside 20–120 minutes.
See `key-soak-120min.log` and `key-soak-cli.json`. All six existing Key smoke
contracts passed again after adding this tool mode. This is not an elapsed-time
DAW soak, allocator audit, or calibrated full-song accuracy evaluation.

### Diagnostic rerun: confirmed failure

The rebuilt diagnostic harness completed another 120 minutes of audio in
1,285.3 seconds and reproduced **232 missing FIFO output samples**, matching
the first run. First onset was 4,864.394667 seconds of audio (81.07 minutes).
Output remained finite, reported latency unchanged at 3,173 samples, and physical
footprint increased only 0.1 MB. No fail-safe primes occurred. The callback-time
ratio was 0.92. This is an unresolved DSP release blocker, not a memory leak
or a passed soak. See `soak-48k-diagnostic.log` and the structured event list in
`soak-48k-diagnostic.json`. `soak-build-provenance.json` records that both runs
linked the unchanged production shared-code library.

[Remaining DSP blockers](remaining-dsp-blockers.md) records reproduction commands,
interpretation limits, and acceptance checks. The diagnostic input transpose
labels describe the vocal generator, not the Transpose-to-Key plugin control.
No production DSP was changed during this DAW/stress follow-up. The three
listening comparisons remain valid for the staged build. Original installed
AUs were restored and verified, and Logic was closed after testing.
