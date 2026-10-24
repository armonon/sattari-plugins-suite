# Evidence-Driven Product Updates

Updated October 14, 2026. **Internal integration, not public release approval.**

## Integration Decision

The OpenClaw/AGENT SATTARI accuracy branch diverges from the newer suite. Its
reports and still-applicable fixes are selectively integrated, not merged
wholesale. The starting point is the newer account integration
`1a596d9b5b63d2839df0d8728111c75797a12175`, which already preserves the suite
consolidation, current UI, four-voice harmony, graph editing, Dynamic Key,
Windows compile repairs and October session/benchmark fixes.

Historical source snapshots are indexed in
[the evidence archive](../validation/openclaw/README.md). Their results explain
engineering decisions; they are not fresh passes for this candidate.

| Source commit | Decision |
|---|---|
| `45e9635` | Port explicit-manual-key persistence and untouched No Result -> Chromatic fallback; preserve legacy session behavior |
| `311c045` | Remove rejected AutoKey confidence from correction-strength scaling |
| `9f6d57b`, `25d139e` | Port time-based 15-second vocal histogram and Temperley profile; retain Aarden for full-mix/sidechain chroma |
| `0cde25d`, `f51f31f`, `32f0a5d` | Port target hold, once-per-fused-frame timer and key/scale/note-mask invalidation; explicit MIDI/graph targets stay authoritative |
| `c63d63c` | Port Studio qualified-rate conversion, counted FIFO priming and 6 ms headroom; keep reset allocation-free |
| `cbd1ce4` | Port remaining host/correction crossfades; retain newer session deduplication, Humanize seed and workflow-reset fixes already present |
| `961b633`, `a87e261` | Port expanded correction-parity and neural timing regression checks; neural-disabled builds must identify omitted neural coverage |
| `rnd/next-gen-20260927` | Archive wide-vibrato findings only; do not enable or import the unproven target-centre experiment |
| `validation/adversarial-expansion` | Preserve reports as historical suite evidence, not current native acceptance |

The new no-harm harness exposed interactions absent from the older branch:
host bypass must consume MIDI note releases; vocal workflows must clear the
instrument detector range; declared harmony control steps must be honored after
state normalization. These are addressed in the integration, with preset/state
thresholds unchanged. No public parameter ID, order, range or default is changed.
Manual key confirmation also records a same-value UI choice after restoring an
untouched session. Vocal rendering now rejects failed writes, non-finite/clipped
or silent output, source-file overwrites and directory destinations.

## Product Order

| Product | Update now / next gate | What this evidence does not prove |
|---|---|---|
| **Auto Pitch** | Integrated AutoKey, target-hold, Studio rate and bypass repairs; add state/preset, 42-render strength parity, neural timing and no-harm regressions. Next: current real-singer renders and level-matched human listening, including breath, consonants, low voices, scoops and wide vibrato | Industry-best sound, solved wide vibrato, transpose timing, ARA host approval or Windows DAW acceptance |
| **Key / Compass** | Keep the newer Dynamic Key engine; distinguish full-mix Aarden evidence from solo-vocal Temperley. Correct the site to remove shipping neural-key claims. Next: held-out modulation, ambiguity and confidence calibration, plus session-isolation stress | That a vocal-profile benchmark approves full mixes, that every chord is a key change, or that rejected neural models should ship |
| **Modular FX / Instrument** | Preserve current consolidation and separately frozen signing evidence. Next: exact-candidate hosted instrument/effect reopen, MIDI note-off, latency-change and removal acceptance in named hosts | That September Auto Pitch tests approve the rack or every third-party plugin |
| **Royal Chain** | Keep the focused vocal-finishing product. Next: real-vocal listening of Tune, de-essing, tone and ambience with Original/level matching; retain stage/preset contracts | That Auto Pitch's Studio repair automatically changes Royal Chain's dedicated Live Tune renderer |
| **Mix** | Keep bounded, reviewable gain/EQ/dynamics proposals and history. Next: multitrack sessions with silence, role locks, conflicting groups, reopen, compare and undo | Best-in-industry automixing or DAW-routing/fader control |
| **Tools / specialist** | Preserve the existing 16-binary candidate scope and dedicated contracts; qualify Arp, Sub, Side Chain, Align, Scaler, Tuner, Scope, Meter and Maqam on current artifacts | That an older adversarial proxy is current release certification |

Vocal/Create remain Modular collections; legacy wrappers retain old-session
compatibility and stay outside the new candidate package. No new merge, cut,
version bump, public download or pricing change is justified by these tuning
reports alone. Product lifecycle flags remain unchanged.

## New Evidence and Remaining Gates

Fresh test records belong in
[`release-evidence/openclaw-integration-2026-10-14`](release-evidence/openclaw-integration-2026-10-14/README.md).
The focused build uses Apple Silicon, embedded CREPE/ONNX enabled, Rubber Band
selected, Signalsmith disabled and ARA disabled. It must not be presented as a
universal/AU/ARA/Windows package qualification. The no-harm harness is registered
as four separate bounded CTest cases; its default 120-minute-audio soak is not
part of that registration.

Studio now reports 3,173 samples at 48 kHz (66.10 ms), 3,038 at 44.1 kHz
(68.89 ms), 6,299 at 88.2 kHz and 6,346 at 96 kHz. Measured delay is not exactly
the host report: the noise-correlation test permits 2 ms and measured about
-0.77 ms. Document the new headroom; do not silently reuse old timing fingerprints.
Host bypass runs the engine to keep history current, so it is not a CPU-saving
switch.

The strict reference is deliberately updated after a controlled diagnostic:
with target hold off, a -215-sample alignment reproduces the old interior
fingerprint segments within 0.00000049; with it on, the targeting changes.
The controlled boundary test improves from 40.84 to 1.61 cents. The old
reference and diagnostic remain archived; the strict tolerance stays 0.0001.
This approves a regression baseline, not human sound quality.

Before release, collect named-host acceptance and human listening on the exact
candidate. The six cleared, freshly rendered vocal pairs are manual-Chromatic
diagnostics, not held-out key accuracy or labelled per-note correction scores.
The no-harm onset probe also finds a single-note AutoKey decision after about
80 ms; wider short-phrase/ambiguity confidence calibration remains required.
Wide/irregular vibrato and Transpose-to-Key timing remain explicit work items.
Model/corpus licenses, corresponding source, signing/notarization and installation
must be approved for the actual distribution artifact. Older signed Modular
payloads do not confer approval on a newly built Auto Pitch.

No paid CI run, remote push, installed-plugin replacement or public deployment is
part of this integration. See [the launch checklist](launch-readiness.md) for
the broader suite gates.

The [polyphonic review](polyphonic-tuning-review-2026-10-13.md) records the fresh
117-check / 52-render result and the real-instrument, attack, stereo and
note-identity work required before that separate mode can be promoted.
