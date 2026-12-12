# Auto Pitch / POLY candidate 20261204.1 — qualification pending

Auto Pitch **0.5.3** and POLY **0.1.3** identify a new internal candidate. The
compiled identity and macOS `SattariCandidateID` must agree with the catalog.
Candidates `20261126.1` and `20261126.2` remain immutable. This document records
the implementation and acceptance plan before staging. Final results belong in
the candidate's immutable `Validation` records; reserving this identity or
successfully building it does not establish performance, DAW or listening acceptance.

## Scope and retained evidence

The previous candidate preserved output in 128 paired native/Rosetta renders
and three limited real-music clips. Its explicit AudioWorkInterval CPU gates
passed, but a 120-second 96 kHz/64 run had two wall-duration and three completion
misses. A separate full-period scheduling diagnostic did not reproduce them;
that did not prove their cause or qualify a real DAW/audio device. Original
failed and passing contexts remain in the RC2 package.

The new implementation captures one host-position snapshot per callback for
both ARA and the insert scheduler. It stops allocating and writing the unused
30-second spectrogram history and does not start the polling inference worker
when no qualified consumer exists. The embedded model remains loadable.

POLY now calculates the known prefix of the next YIN difference frame one
128-sample processing quantum earlier. It completes the original frame at the
original analysis boundary with the same per-lag accumulation and normalization
order. Frame size, hop, latency, mono tracking and target selection are unchanged.
The fixed cache is touched during host preparation, never allocated on the
audio thread. Generation, source and mode checks invalidate stale work; silence,
onsets, seeks and missed prefixes fall back to the original full calculation.
Native integration tests compare exact PCM and tracker snapshots across
44.1/48/96 kHz, realtime/offline, 64/128/irregular host buffers and discontinuities.
Standalone arm64/Rosetta tests additionally cover exact helper arithmetic and
allocation behavior. These tests do not substitute for signed-bundle timing.

Separate Studio-vocal measurements exposed a further bottleneck after the first
POLY fix: all four 2-second 96 kHz/64 mono rows (Natural/Classic Style, AutoKey
off/on) exceeded the deadline, with roughly 1.83–1.87 ms AU CPU p99 and up to
2.01 ms whole-worker CPU. Exact RC2 audio, complete queues and valid host APIs
ruled out a broken measurement host. Every CPU overrun aligned with the YIN hop.
Preserve this failed implementation, its signed bundles, source snapshot, tested
native binaries and all four measurements as pre-vocal-fix evidence.

The mono tracker now batches 64 independent lags. It preserves the original
per-lag addition order, double-precision products and normalization. On the
qualified Apple Clang arm64 build, the implementation also preserves the
original compiler's separate multiply/add bulk and fused final zero-to-three
terms; x86_64 retains its separate operations. Standalone tests compare byte-for-
byte against the original scalar loop under production optimization and LTO.
The scalar path remains available through a stopped-only, unsaved contract
switch. Processor comparisons exercise actual PCM and tracker results through
mono/stereo layouts, 44.1/48/96 kHz, realtime/offline, different buffer sizes,
state restoration, MIDI, bypass and transport changes. A faster isolated helper
benchmark is not a substitute for fresh whole-plugin deadline qualification.

The first integrated mono batching attempt still exceeded the strict gate:
four exact-audio smoke rows had AU CPU p99 around 570–592 microseconds against
a 500-microsecond limit, steady overruns at the analysis hop, and a separate
first-callback reset overrun. Those failed measurements and that source/stage
are retained as a second implementation iteration, not accepted results.

The mono implementation also calculates the known prefix between neighboring
processing quanta, retaining the original analysis boundary and floating-point
rounding. At 64-sample host buffers, pending preparation runs in the intervening
partial callback, before the next full processing quantum. Generation,
source/mode and live-path checks reject stale work, while
silence/onset and invalidation cases use the exact full helper. Fixed cache
storage is touched only during preparation. The processor contract verifies
both prefix consumption and actual fallback while comparing exact PCM and
tracker outputs to the scalar reference.

For mono Studio correction, the canonical initial reset now runs at the end of
host preparation, after all engine buffers exist. A pristine-state flag and
engine-setting signature allow the first playing callback to reuse that reset.
State restore, a changed mode/transpose setting, or any previous positive-length
audio invalidates reuse, including partial, stopped, unknown-transport and
bypassed callbacks. Existing live/transpose reset behavior is retained. This
addresses redundant startup work; dirty seeks still perform their required
reset and need separate host acceptance. Contracts compare the old first-start
behavior, prepared starts and explicit resets, including 44.1 kHz resampling.

The first prefix implementation preserved exact audio but moved its roughly
200-microsecond cost onto the other busy 128-sample processing quantum. All
remaining ordinary-fixture CPU misses moved with it; the intervening 64-sample
callbacks remained almost idle. Preserve those failed final4 measurements.
The scheduler change above dispatches pending mono preparation in that idle
partial callback and keeps its original denormal-control scope. A focused
contract checks the actual prepare/consume callback phases; exact-audio tests
remain the independent behavior gate. Startup callbacks in the failed timing
study had fallen to approximately 14–36 microseconds, resolving that separate
duplicate-reset cost.

An additional onset fixture exposed a different failure during long silence:
approximately 1.4-millisecond periodic callbacks, with a roughly 1.7-millisecond
maximum, also exceeding the 96 kHz/128 deadline. An instrumented run of the same
signed final4 AU and exact RC2 audio located the dominant sampled work in
Rubber Band's resampler ratio selection. Its linear Farey search can approach
the 192,000-denominator bound as the correction ratio approaches unity. The
proposed optimization collapses runs of identical search branches while
preserving the original epsilon, exact rational result and exit selection.
Differential tests against the original search and fresh signed-bundle timing
are required before accepting it. The trace is diagnostic evidence, not a
passing deadline measurement; original uninstrumented failures remain intact.

The rational-search and deferred-prefix iteration passed the targeted onset,
silence, seek and hard-tuning diagnostics at 96 kHz/64 and /128 with exact RC2
audio. Three of its four ordinary 96 kHz/64 vocal cases still exceeded the strict
deadline gate. A separate instrumented run located further sampled work in
building Rubber Band's changing-ratio phase table. The next optimization computes
only the current phase record, using identical geometry and the original phase
grid size. Fixed-ratio filters and the audio reconstruction math are unchanged.
A literal pre-change resampler oracle checks complete output and state behavior;
new signed-plugin measurements must establish whether this provides enough CPU
headroom. Retain all ten prior diagnostic outcomes, including the three failures.

The on-demand phase iteration passed all eleven short vocal/POLY deadline
diagnostics with exact audio. Its first longer vocal run stopped when the
ordinary fixture-stream thread stalled for approximately 59 milliseconds and
starved the fixed input queue. Preserve that incomplete run as a failure;
passing short checks and completed callbacks do not establish sustained
qualification. Any measurement-host correction must preserve the input and
strict callback gates and retain its own source and equivalence evidence.

Automated Ardour 9.11 tests then exposed an independent VST3 integration defect:
host bypass and Correction Off lost the beginning of an export during latency
pre-roll. A host delay control retained the onset, and direct VST3 comparisons
reproduced the loss only on a negative timeline for both products. Ardour's
captured plugin clock advanced continuously through negative time into zero;
JUCE had clamped it to zero, making the processor treat successive pre-roll
blocks as seeks and clear its buffered audio. These two VST3 targets now opt in
to preserving the signed sample clock. Genuine seeks still reset the processor.
The fix requires fresh direct-wrapper and actual DAW regression checks on the
new signed files; prior-source host and timing passes do not carry forward.

The same audit found a separate AUv2 rounding defect. Its wrapper advanced
negative integer sample positions by one sample, then removed that offset at
zero. The resulting false seek discarded the delay history. Direct native and
Rosetta AU tests reproduced the defect in both products using host transport
callbacks and, separately, offline render-timestamp fallback. The two AU targets
now opt in to signed nearest-integer rounding. Positive-timeline audio and
genuine-seek controls must remain exact; the VST3 and AU fixes require new
artifact-specific wrapper, host and regression results together.

Neural correction remains unavailable, saved settings remain compatible, and
YIN stays active. The
existing harmonic-mask/YIN optimizations and fixed-transpose workflow remain.
Select transpose while stopped and restart for host compensation; continuous
transpose-automation timing is not an accepted feature.

## Deadline investigation and qualification

Fresh 120-second RC2 control and instrumented runs reproduced CPU and completion
misses at 96 kHz/64 under the existing half-period Mach computation policy.
Retain both failures. The System Trace retained only audio seconds
77.875–112.359, not the full run. Within that covered window, large wall-only
stalls were traced to swap decompression while the test host read its large
precomputed stimulus; one production fault was in the unused spectrogram-history
write loop removed above. Separate overruns contained actual P-core compute
without VM overlap. Fixture paging therefore does not explain away DSP peaks.

The new external measurement host uses two fixed 64-slot SPSC queues and
128-frame scratch, pre-touched and process-locally locked within a 192 KiB cap.
An ordinary thread reads the long fixture and captures output. Queue starvation,
overflow, sequence errors, failed locking or incomplete drain reject the run.
The audio worker never waits for a queue. A separate metadata publication keeps
collector reads race-free after the audio handoff. Preserve the original failed
host, trace and source provenance alongside this corrected measurement host.

Measurement-host revision 2 (2026-12-06) addresses the stalled longer vocal run.
That run's single ordinary thread both generated input and drained output; one
~59 ms stall starved a 64-slot input queue (42.7 ms at 96 kHz/64) while the output
queue was full, on a host with most of its swap in use. Revision 2 changes only
the ordinary side: 512-slot rings (341 ms at 96 kHz/64) inside a 1,536 KiB
pre-touched, locked arena; separate user-interactive producer and collector
threads, each still the sole owner of its queue endpoint; and capture storage
(output PCM and per-callback measurements) pre-sized, pre-touched and locked
before rendering, failing closed if locking fails. The render-worker code
(pacing, half-period Mach policy, AudioWorkInterval, timing brackets, queue
handling and failure paths), fixture generation, input digests and every
CPU, deadline, starvation, overflow, sequence, drain, exact-audio and latency
gate are unchanged; a source transformation refuses to apply if the render
worker differs. The gate checks the new ring size exactly and also requires the
capture lock to succeed. The first host, its failed run and its tests stay
under `streaming-host-revision`; revision 2, its transformation and diffs are
under `streaming-host-revision2`. Deeper queues tolerate ordinary-thread
stalls. They do not hide plugin cost: any starvation still fails the run.

Acceptance retains AU CPU p99 at or below 75% of the callback period and maximum
CPU at or below 100%, including startup. It additionally requires whole-worker
CPU maximum at or below 100% and **zero whole-worker completion deadline misses**.
Report AU and whole-worker wall times, startup, absolute completion lateness,
queue watermarks and host load without removing inconvenient callbacks. Exact
input/output comparison against RC2, complete sample counts and unchanged
latency are independent gates. No repeated-until-pass qualification or policy
relaxation is permitted. This device-free AudioWorkInterval harness cannot
establish DAW/device acceptance by itself.

POLY and Studio vocals use separate identified AU hosts, explicit read-back
settings and immutable RC2 audio references. The first signed POLY implementation
passed its 120-second 96 kHz/64 full/Bass/stereo/AutoKey-on run with 180,000
callbacks, zero CPU/wall/completion misses and exact audio. That result is
retained with its source identity; a subsequent shared-source change requires
qualification of the final staged bytes. Vocal Style and the separate
`classicMode` control must be named independently in coverage reports.

### Final10 result and startup page residency (2026-12-07)

The ad-hoc signed final10 stage passed all 30 build, wrapper-MIDI, pluginval
and native checks, plus the AU/VST3 negative-timeline wrapper checks on arm64
and x86_64 and whole-AU parity. Its timing run with measurement-host
revision 2 completed 14 of the planned 120-second rows. POLY 48 kHz/128 was
not reached. All 14 rows had exact audio. **11 passed and 3 failed** on a
single whole-worker completion miss each:

| Row | Callback | Wall | CPU | Period |
|---|---|---|---|---|
| Studio 96 kHz/64 Natural, AutoKey on | 79 | 891 us | 561 us | 667 us |
| Studio 96 kHz/128 Classic, AutoKey off | 64 | 2,206 us | 257 us | 1,333 us |
| Studio 48 kHz/128 Natural, AutoKey off | 19 | 2,761 us | 853 us | 2,667 us |

All three misses fall in the 1-second startup window. Wall time far exceeds
thread CPU time, so the worker was off-CPU, not computing. Startup CPU maximums
stayed under budget. Outside startup, the highest wall fraction across all
rows was 0.80 (POLY: 0.60). The host had about 10.9 GB of its 12 GB swap in
use and about 66 MB free. The ordinary producer thread stalled for up to
14.5 ms in the same runs, and other sessions were building concurrently. The
working hypothesis is page-ins of plugin code first executed a few dozen
callbacks into playback. These are failures. They stay recorded as final10
evidence and are not re-labelled as host noise.

The next iteration adds `plugins/auto-pitch/src/ImagePrefault.h`. At the end
of `prepareToPlay` it applies `MADV_WILLNEED` to the plugin image's
file-backed `__TEXT` and `__DATA_CONST` segments, then reads one byte per
page. On the native arm64 build that is 2 segments, 435 pages, 7.1 MB. It
changes no DSP state, allocates nothing and never runs on the audio thread.
`SATTARI_AUTOPITCH_IMAGE_PREFAULT=0` disables it so the same bytes can be
compared with and without it. The prepared-start contract now requires exact
PCM and tracker output, unchanged latency and pristine-reset reuse with the
residency pass on and off (48/96 kHz; 64, 128 and irregular buffers). The OS
can still evict pages under later memory pressure. Deadline benefit is **not
established** until the full timing matrix passes once on a freshly staged,
signed candidate on an idle host without swap pressure.

### POLY attack clarity (2026-12-09, unqualified)

POLY was rendered on seven real guitar, electric-piano and synth recordings, each
as recorded and at +/-35 cents (21 renders). Tuning was already accurate, but note
attacks were softened. The vocoder accumulated each partial's phase independently
and never realigned it at a new note; even unshifted bins drifted.

`updatePolyAttackAnchor` now finds one attack position per frame for all channels.
Each spectral region is moved by whole bins and rotated by one phase measured from
that attack, so partials line up there as they did in the input.

| Measure | Previous | New |
|---|---|---|
| Mean attack-rise loss, 21 real renders | 7.2 dB | 4.1 dB |
| Mean tuning offset, same renders | 0.3 cents | 0.6 cents |
| Worst tuning offset | 1.2 cents | 3.1 cents |
| Corrected-attack error, 48 kHz synthetic plucks | +3.1 dB | -11.6 dB |

Attack rise improved in 17 of 21 renders; the other four lost 0.3-0.4 dB more.
With Amount at zero the new engine returns its input to below -139 dB.
Earlier grouping of harmonics and single-frame pitch estimates at attacks were also
tried; neither helped on the real recordings and both were removed.
Latency is unchanged. Human listening has not happened yet. This deliberately
changes POLY's audio, so the exact-RC2-audio gate needs a new reference for POLY.

**Held-note defect found and fixed (2026-12-10).** An independent review found
that the first version realigned every partial at every attack, including notes
already sounding. In the real engine a held 449 Hz tone (A4 +35 cents) under short
noise hits lost its correction or dipped by up to 30 dB; the previous engine did
not. The table above is from that first version.

Only partials that at least doubled in magnitude since the frame before the attack
are now realigned. Held tones under hits every 30 to 500 ms stay level within
0.03 dB and tuned (56 dB above the uncorrected pitch) at 48 and 96 kHz. On the same
21 real renders the mean attack-rise loss is 4.5 dB (previous engine 7.2), better
in 16, with a worst regression of 1.5 dB. The polyphonic contract covers both cases.

### Lost qualification workspace (2026-12-08)

`/tmp/sattari-tuning-20261204` was erased by a restart on 2026-12-08. The final10
bundles, raw timing data and measurement-host revision 2 are gone; only the results
recorded in this document remain. Keep future qualification tools and evidence
outside `/tmp`. The host must be rebuilt before timing can be qualified.

## External alpha 20261210.1 (Auto Pitch 0.5.4, POLY 0.1.4)

This candidate reuses the 20261204.1 audio engine with the startup residency pass
and the new editor. POLY's attack alignment is compiled in but off by default until it has been
listened to, so this alpha uses the previous synthesis.
`SATTARI_POLY_ATTACK_ANCHOR=1` turns it on for comparison.
`scripts/package_tuning_alpha.py` turns the frozen candidate into one installer,
a tester guide, an uninstaller and the matching source archive.

`/tmp/sattari-tuning-20261204` was erased by a restart on 2026-12-08. The final10
bundles, raw timing data and measurement-host revision 2 are gone; only the results
recorded above remain. The strict 120-second deadline matrix has therefore not been
run on this candidate, and the tester guide lists possible startup clicks as a
known issue. Keep future evidence outside `/tmp`.

## Build and exact-artifact sequence

Use a durable folder outside `/tmp`, previously `/tmp/sattari-tuning-20261204/build-native`, for native correctness and a
separate `build-universal` for final arm64/x86_64 AU/VST3. Use Release, macOS13.3,
the pinned required ONNX1.22.0 SDK, Rubber Band, and copying after build OFF.
The focused root is `packaging/tuning-candidate`; the root suite supplies the
complete native contract set. Do not run builds during timed qualification.

Only after production, test, metadata and documentation edits are settled:
prepare a fresh state with `scripts/freeze_tuning_candidate.py`, record builds,
stage once, qualify the exact staged bytes, and freeze the unique identity.
Record new correctness, audio-preservation, callback CPU/startup/wall/completion,
wrapper, host and distribution results. Preserve failures rather than replacing
their labels. Old passes do not qualify changed code.

The stage command optionally accepts `--sign-identity` with a Developer ID
Application identity or fingerprint. Omission keeps the ad-hoc default. Runtime
embedding finishes first; nested libraries and bundles are signed inside-out,
then actual signatures, architectures and portable dependencies are verified.
The signature/team/runtime/timestamp metadata is recorded and checked again at
freeze. All wrapper and DAW checks must use the final signed files. Re-signing
after tests changes the artifacts and requires requalification. Signing does
not imply notarization or public-release approval; no submission occurs here.

## Reversible host installation

`scripts/tuning_plugin_transaction.py` handles exactly four user-level bundles:
the Auto Pitch/POLY AU and VST3. It does not touch system installations, user
projects, DAW preferences or caches, and never terminates a host. Hosts and
validators must be closed before replacement. Use a persistent transaction
directory outside the checkout and all plugin folders, for example under
`~/Documents/Sattari-Validation-Backups/20261204.1`.

1. `prepare --transaction PATH --candidate STAGED_BUNDLES --candidate-id 20261204.1`
   captures exact original/candidate inventories and durable external backups.
2. `install --transaction PATH` checks backups/current files before replacement.
3. Run host checks only after verifying the loaded module path, compiled ID and
   installed bundle hashes against the staged candidate.
4. Close hosts and run `restore --transaction PATH`, then `status`. Interrupted
   install/restore operations can recover from the same manifest. Changed user
   files, corrupt backups and conflicting transactions are refused; no force
   option exists. External backups remain after restoration.

Inventories cover bytes, directory/file modes, symlinks, extended attributes and ACLs.
The private backup manifest is recovery data, not material to ship in a release.
Record and restore host settings separately if a host needs them. Do not
overwrite unsaved projects or assume cache contents prove which binary loaded.

## Host and acceptance matrix

Primary installed hosts are Logic Pro Creator Studio13.0 AU and Ableton Live
12.4.16 VST3, both products. FL Studio26.1 and Ableton AU are additional lanes
only if actually exercised. Logic is arm64-only. System Auto Pitch duplicates
are root-owned/inaccessible and must remain untouched; loaded-path proof is
required. Virtual routing devices do not establish physical-interface coverage.

For each supported lane, record exact scan/load identity, editor operation,
48 kHz/128 and 96 kHz/64/128 playback, sustained full POLY/AutoKey operation,
offline versus realtime output, save/close/reopen, bypass/automation, transport
loops/seeks and four-instance operation. Logic can create realtime bounces;
Ableton needs a resampling/print-track recording versus offline Export. Preserve
complete audio/layout/compensation evidence without normalization or dither.
MIDI acceptance requires incoming notes to affect the intended target/harmony;
AU API acceptance alone does not establish Logic routing with the `aufx` type.
ARA is qualified only when the exact host actually binds the clip reader.

An automated packaged-DAW lane may use its documented session and scripting
interfaces to create isolated projects, render, save and reopen them. Such a lane
must identify the actual host, loaded plugin bytes, configuration and tested
behaviors. It does not establish Logic or Ableton compatibility, editor operation,
physical-device scheduling or ARA binding in an untested host. App-specific
temporary settings may be isolated reversibly without changing existing user
settings; preserve exact setup and cleanup evidence. Do not infer host approval
from a standalone contract executable or a generic plugin scan.

Human listening on representative vocals and mixes, supported device/host/OS
acceptance, clean installation/update, final artifact-specific source/notices,
and distribution trust remain open until completed evidence says otherwise.
A Developer ID Application identity is available; the default notarization
credential profile and Developer ID Installer identity were not available at
initial inspection. No platform trust, device or listening pass is inferred
from synthetic tests, a successful signature, or the presence of an SDK.
Notarization is deferred at the user's request; missing local credential
profiles must not be treated as notarization approval or a reason to request
secrets. The candidate remains an internal qualification build until its
recorded acceptance scope supports a wider release.

### Published: 0.1.0-alpha.1 (2026-12-11)

Built from `2b7c107`, frozen as candidate 20261210.1. All 20 native tests and all
24 exact-file checks passed (arm64, and x86_64 under Rosetta). Apple accepted the
disk image; its tickets are stapled. The public download was fetched back and
matched byte for byte.

- Page: https://thecreatingco.com/auto-pitch-poly/
- Release: https://github.com/armonon/studio-downloads/releases/tag/sattari-tuning-v0.1.0-alpha.1

Not verified: listening, named DAWs, auval, VoiceOver, a clean-Mac install, a
physical Intel Mac and the strict startup timing matrix.

### Replaced by 0.1.0-alpha.2 (2026-12-11)

Same frozen plugins in a disk image with an "Install Auto Pitch + POLY" app,
which installs them for the current user. The app, the disk image and each
plugin are notarized and stapled. The page download was fetched back and
matched byte for byte. Release:
https://github.com/armonon/studio-downloads/releases/tag/sattari-tuning-v0.1.0-alpha.2
