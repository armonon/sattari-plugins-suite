# OpenClaw / AGENT SATTARI evidence archive

Imported October 12-14, 2026. These are **historical reports, not qualification
of the current product**. Original contents and directory structure are preserved
inside each snapshot. A PASS belongs to the source/build named in that report.

| Snapshot | Repository / branch | Immutable source commit |
|---|---|---|
| `accuracy-20260929` | `armonon/sattari-plugins-suite`, `fix/autopitch-accuracy-20260923` | `08b7ad4f8a4838af2d8b507c95163da3a4044fb5` |
| `research-20260929` | same repository, `rnd/next-gen-20260927` | `9092f51b6d2b5f5279188681da77d4f13b704a9f` |
| `adversarial-20260826` | same repository, `validation/adversarial-expansion` | `48a2449a34be6690d62209c0bd0efddbef30332d` |

## Start Here

- [Accuracy rounds, corpus descriptions, metrics and rejected experiments](accuracy-20260929/validation/accuracy_20260923/README.md).
- [44.1 kHz repair review](accuracy-20260929/validation/auto-pitch/2026-09-29-44k1-fix-review.md).
- [Original c63d63c qualification](accuracy-20260929/validation/auto-pitch/qualification/2026-09-29-c63d63c.md).
- [Wide-vibrato experiment and negative real-singer findings](research-20260929/validation/wide-vibrato/README.md).
- [Historical adversarial suite report](adversarial-20260826/validation/adversarial/ADVERSARIAL_QA_REPORT.md).
- [Current integration decisions and product upgrade order](../../docs/openclaw-product-updates-2026-10-13.md).

## Limits

This is a selected report/metric/script archive, not every file in those branches.
Archive-only Git attributes preserve original CSV line endings and patch context
spaces; production-source whitespace checks are unchanged.
No private vocal recordings, sealed listening answers, or credentials were imported.
Original scripts may reference another Mac's paths, build directories, optional
Python packages, and locally licensed datasets. Importing a script does not run it
or establish a right to redistribute its audio or models. Research-only corpora
must not become product assets.

The generated-singer holdout is not the real-singer holdout. Synthetic results
cannot replace CSD/vocadito checks or human listening. Automated blind proxies
are not human preference scores. A report processing 60 minutes of audio faster
than realtime is not a 60-minute wall-clock DAW soak.

Experimental look-ahead and wide-vibrato patches remain archived data, not
production code. The imported September golden fingerprints do not approve a
new October render or supersede current session, harmony, ARA, or wrapper tests.
