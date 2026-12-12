# StemDeck real-music corpus

The audio corpus is intentionally not committed. Put licensed or privately owned
full-length files beside a version-1 `corpus.json` manifest and run:

```bash
cmake --build build/stemdeck --target StemDeckCorpusGate
```

```bash
./build/stemdeck/StemDeckCorpusGate /path/to/corpus.json build/stemdeck/corpus-report.json
```

Use `corpus.example.json` as the schema template. Paths may be absolute or
relative to the manifest.

## A real-music key corpus you can fetch: FMAK

`scripts/fetch_fmak_corpus.py` builds a key-only corpus from FMAK (key and mode
labels for 5,489 Free Music Archive tracks, CC BY 4.0) on FMA's full-length
audio, keeping only tracks whose artist licence allows it (by default no
NonCommercial and no NoDerivatives) and writing `ATTRIBUTION.txt`.

```bash
python3 scripts/fetch_fmak_corpus.py --dry-run
```

```bash
python3 scripts/fetch_fmak_corpus.py --tracks 60
```

```bash
./build/stemdeck/StemDeckCorpusGate validation/fmak/corpus/corpus.json build/stemdeck/key-report.json
```

The dry run fetches only the 273 kB label file and prints how its columns were
understood. The full run fetches FMA's 342 MiB metadata archive and one 1.7 GB
audio archive (more with `--zips`). Everything lands in `validation/fmak/`,
which is gitignored.

### Key scope

The manifest it writes has `"scope": "key"`. That mode:

- requires an expected key on every track;
- passes on **corpus accuracy** against `minimumKeyAccuracy` (default 0.5), not on
  every track being right, because no key detector is;
- reports exact accuracy and the standard MIREX weighted score (fifth 0.5,
  relative 0.3, parallel 0.2) for the effective, DSP and neural answers;
- prints `REAL_CORPUS_KEY_OK` and the line
  `SCOPE: key only. BPM, beat grid and meter are NOT certified by this run.`

It does not relax the full gate: a manifest without `scope` (or `"full"`) still
has to grade two dimensions per track.

### What the default run gives (measured 2026-12-06)

On `110-124.zip`, 190 of 223 tracks fail the licence filter. That leaves 30
tracks and 143 minutes. The gate takes about 17 minutes on an M-series Mac, and
two runs give identical numbers. Effective key is 80.0% exact and 84.0% MIREX.
The DSP engine alone is 63.3% / 72.7%, and the neural engine alone is 76.7%
exact. To get a larger corpus, add archives with `--zips` (or use `--allow-nc`
for internal measurement only).

`EXCLUDED_TRACKS` in the script lists real recordings the gate refuses as
generated: acoustic-era transfers with no energy above 8 kHz. Extend that
list, with a reason, rather than loosening the guard.

## A real-music tempo corpus: GiantSteps Tempo

`scripts/fetch_giantsteps_tempo.py` builds a tempo-only corpus with
`"scope": "tempo"` from GiantSteps Tempo. The set has 664 electronic-dance-music
tracks with human tempo labels:
- **v1:** forum corrections.
- **v2:** crowdsourced taps. This is the default.

Both label sets are CC BY-SA 4.0. The audio is 2-minute Beatport previews,
which are copyrighted and for internal evaluation only.

```bash
python3 scripts/fetch_giantsteps_tempo.py --dry-run
```

```bash
python3 scripts/fetch_giantsteps_tempo.py --local-audio ~/Projects/sattari-plugins-main/validation/giantsteps/wav --local-only --out validation/giantsteps-local
```

The second command uses audio already on disk. 36 tracks from the GiantSteps
key set that was fetched earlier for key training overlap the tempo set, and
nothing is downloaded. Without `--local-only` it downloads the remaining
previews (about 1 GB, md5-checked).

Tempo scope reports the standard metrics for the effective, DSP and neural
answers:
- **Accuracy1:** within 4%.
- **Accuracy2:** within 4% after allowing x2, x1/2, x3 and x1/3.
- **Within 0.5 BPM:** reported, but **not certifiable from this set**. v1 and v2
  differ by more than 0.5 BPM on 409 of 661 tracks, so the labels themselves are
  only good to about ±1 BPM.

The corpus passes on Accuracy1 against `minimumTempoAccuracy`. The previews are
not full-length, so long-range behaviour (drift, long intros) is not covered.

If a track carries `alternateBpm` (the fetcher writes the other label set
there), the gate also prints every metric against it. That line is
informational and is never a pass criterion. It shows how much of a "within 0.5
BPM" miss is the label rather than the analyser.

In single-dimension scopes (`key`, `tempo`) each track prints `HIT` or `MISS`
for the graded answer. `FAIL` is kept for a track that could not be graded at
all (too short, missing label, generated audio). These used to print `PASS`
beside an octave error, because `pass` there means "valid to grade".

### What the local 36-track run gives (measured 2026-12-07)

| | Acc1 | Acc2 | within 0.5 BPM of v1 |
|---|---|---|---|
| Effective | 86.1% | 91.7% | 72.2% |
| DSP | 88.9% | 88.9% | 69.4% |
| Neural | 86.1% | 91.7% | 72.2% |

The run takes about 15 minutes. 36 EDM tracks is enough to find bugs. It is not
enough to calibrate a confidence threshold.

### Engine agreement

The gate also splits the effective tempo by `TrackAnalysis::crossCheckTempo`:
whether the DSP and neural tempos land within 4% of each other. The app uses
this signal to mark a BPM as uncertain. It prints
`engines agreed on N: ...` and `engines disputed M: ...` and writes
`engineAgreed*` / `engineDisputed*` to the report, plus a per-track
`tempoCheck`. On the 36 local tracks the engines agreed on 30 and all 30 were
right, which turned out to be optimistic.

### The full set (measured 2026-12-08)

Without `--local-only` the fetcher downloads the remaining previews (661 with v2
labels, 862 MB, md5-checked). The gate is single-threaded per process, so shard
the manifest and run several processes; four shards take about 25 minutes. 2
LOFI encodes have no energy above 8 kHz and are refused by the generated-audio
guard, which is correct behaviour for that guard and costs 2 tracks.

| 657 graded tracks | Acc1 | Acc2 |
|---|---|---|
| Effective | 87.7% | 93.5% |
| DSP | 80.4% | 87.7% |
| Neural | 87.7% | 93.5% |
| Engines agreed (521) | 95.4% | 100% |
| Engines disputed (136) | 58.1% | 68.4% |

Measured with the DSP 3:2 guard retuned on this same set (it was 72.1% before).
It gains on every one of 200 random halves, but there is no second
tempo-labelled corpus to confirm it on and the set is all EDM. Always run FMAK
too and compare its DSP tempos before and after: an earlier version of this rule
passed here and broke three FMAK tracks. Each track's report now carries `dspTempoGuard` (the
guard's inputs), so candidate rules can be scored offline without a new run.

## What the gate grades

**The effective answer — what the app would actually use.** `MainPluginProcessor`
runs the DSP analyser first and then lets the neural beat/key models override it,
but only above their confidence floors. The gate reproduces that selection
exactly and decides PASS/FAIL on the result.

It also reports the DSP and neural answers separately, so the report can settle
the question the confidence floors exist for: **is the model earning its
override?** That is not knowable from synthetic signals, which is the whole
reason this gate exists.

If ONNX is not compiled in, or a model file is missing, the run still grades the
DSP path and prints:

```
NOTE: a neural model was unavailable, so this run did NOT certify the neural path.
```

## What it refuses

| Check | Rule |
|---|---|
| Truth label | `sourceType` must be `real_music` |
| **Generated audio** | measured, not declared — see below |
| Per-track length | `minimumDurationSeconds`, default 120 |
| Corpus size | `minimumTracks` (5) and `minimumMinutes` (20) |
| Shallow grading | at least two of bpm/key/meter graded per track, on average |

That last one matters: a manifest specifying only `expectedBpm` used to print
`REAL_CORPUS_OK`, which reads as "accuracy certified" when only tempo was ever
checked.

### Generated audio is measured, not taken on trust

A `sourceType` string is a declaration, not evidence, and this project's specific
recurring failure is certifying on synthetic signals. So every file is profiled:

- **`hfEnergyRatio`** — energy above 8 kHz over total energy. A real recording
  always has some: hiss, room tone, cymbal bleed. A generated tone has
  mathematically none. Floor: `1e-5`.
- **`spectralChange`** — mean frame-to-frame change in log-magnitude, measured
  only over bins above −60 dB of the frame peak. Catches held tones and looped
  buffers. Floor: `0.02`.

Either one failing rejects the track. Both measured values go into the report so
a false positive is diagnosable rather than mysterious.

Measured on this repo's own fixture shapes:

| Signal | hfEnergyRatio | spectralChange | Verdict |
|---|---|---|---|
| sine + amplitude envelope | 0.0 | 0.10 | rejected |
| broadband noise | 0.64 | 0.30 | accepted |
| bass + harmonics + transients | 3.6e-3 | 1.20 | accepted |

Those numbers come from the detector's own self-test, which runs with the
ordinary contract suite:

```bash
ctest --test-dir build/stemdeck -R StemDeckCorpusSelfTest --output-on-failure
```

It is wired into CI rather than run by hand because it caught a real defect the
first time it ran: the detector was originally an AND of both tells, and an
amplitude-modulated sine cleared the movement test while having zero HF — so
this repo's own fixture would have passed as real music.

**Scope limit, stated plainly:** the self-test validates only the synthetic side
of the thresholds. Whether real music ever trips them cannot be known until a
real corpus exists. If a legitimate track is rejected, read `hfEnergyRatio` and
`spectralChange` from the report before changing a floor.

## Truth annotation

BPM, key and meter expectations must come from an independent trusted
annotation, **not** from StemDeck itself. Grading the app against its own output
measures self-consistency, not accuracy.
