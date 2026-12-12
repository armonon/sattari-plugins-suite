#!/usr/bin/env python3
"""Freeze and run R7 only after the parent provides the completed build hash."""
from pathlib import Path
import argparse, csv, datetime, hashlib, json, shutil, subprocess, sys, time

BASE = Path(__file__).resolve().parent
REPO = BASE.parent / 'autopitch-recovery/source'
BUILD = BASE.parent / 'autopitch-recovery/build'

def sha(path): return hashlib.sha256(path.read_bytes()).hexdigest()
def utc(): return datetime.datetime.now(datetime.timezone.utc).isoformat()

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--execute-after-build-ready', action='store_true')
    parser.add_argument('--expected-executable-sha256', required=True)
    parser.add_argument('--expected-commit', default='aa6afb0')
    args = parser.parse_args()
    if not args.execute_after_build_ready:
        parser.error('Requires explicit build-ready signal before DSP')
    traces = BASE / 'vocal-traces-r7'
    if traces.exists(): raise RuntimeError('Refusing to overwrite existing R7 traces')
    commit = subprocess.check_output(['git', '-C', str(REPO), 'rev-parse', 'HEAD'], text=True).strip()
    if not commit.startswith(args.expected_commit): raise RuntimeError('Unexpected frozen R7 source commit')
    built = BUILD / 'AutoPitchVocalEvaluation'
    if sha(built) != args.expected_executable_sha256: raise RuntimeError('Unexpected evaluator build hash')
    exe = BASE / 'qualification/r7-frozen-tools/AutoPitchVocalEvaluation'
    exe.parent.mkdir(parents=True, exist_ok=True)
    if exe.exists():
        if sha(exe) != args.expected_executable_sha256: raise RuntimeError('Conflicting existing frozen copy')
    else: shutil.copy2(built, exe)
    if sha(exe) != args.expected_executable_sha256 or sha(built) != sha(exe):
        raise RuntimeError('Evaluator changed during freeze')
    scorer = REPO / 'scripts/evaluate_autopitch_vocadito.py'
    source = REPO / 'plugins/auto-pitch/tools/auto_pitch_vocal_evaluation.cpp'
    baseline = BASE / 'vocal-metrics-r6.json'
    if sha(baseline) != '780313d3a3e9b8f477e3abf7e2fdf253cc105c1e24e95d0e875a4bac1a14d367':
        raise RuntimeError('R6 baseline metrics changed')
    argv = ['/usr/bin/arch', '-arm64', str(exe), str(BASE / 'corpus'), str(traces)]
    provenance = {'status': 'running', 'started_utc': utc(), 'commit': commit,
                  'production_checkpoint': '13ad94c', 'argv': argv, 'binary': str(exe),
                  'sha256_before': sha(exe), 'evaluator_source_sha256': sha(source),
                  'scorer_sha256_before': sha(scorer), 'baseline_metrics_sha256': sha(baseline),
                  'raw_trace_center_schema': 2, 'secondary_center_adjustment_samples': 0,
                  'method': 'Identical fixed settings to R6: all 40 native-rate mono WAVs, four profiles, neural off, Alto/Tenor source. Public annotated regression; no tuning or fitted lag.',
                  'expectation': 'Detector and input paths unchanged; all 160 pitch/control telemetry traces should be exactly identical to frozen R6. Vendor reset may change processed audio output.',
                  'timing_scope': 'Contended functional run, including concurrent R6 offline neural evaluation. No CPU or realtime timing claim.',
                  'known_risks': 'R6 corpus and independent heavy-noise regressions remain visible; identity does not resolve those failures.'}
    destination = BASE / 'vocal-run-provenance-r7.json'
    def save(): destination.write_text(json.dumps(provenance, indent=2) + '\n')
    save()
    started = time.monotonic()
    with (BASE / 'vocal-evaluation-r7.log').open('w') as log:
        rendered = subprocess.run(argv, stdout=log, stderr=subprocess.STDOUT)
    provenance.update(exit_code=rendered.returncode, wall_seconds=time.monotonic() - started,
                      completed_utc=utc(), sha256_after=sha(exe), scorer_sha256_after=sha(scorer))
    provenance['binary_unchanged'] = provenance['sha256_before'] == provenance['sha256_after']
    if rendered.returncode or not provenance['binary_unchanged']:
        provenance['status'] = 'render_failed_or_binary_changed'; save(); return 1
    records = list(csv.DictReader((traces / 'manifest.csv').open()))
    expected = {(f'vocadito_{i}', p) for i in range(1, 41) for p in ['Studio', 'Extreme', 'Ultra', 'Range']}
    assert len(records) == 160 and {(r['clip'], r['profile']) for r in records} == expected
    assert {r['center_schema'] for r in records} == {'2'}
    assert all(r['finite'] == '1' and float(r['output_peak']) > 0 for r in records)
    provenance.update(renders=160, all_renders_finite=True, all_renders_nonzero=True,
                      manifest_sha256=sha(traces / 'manifest.csv'))
    metrics = BASE / 'vocal-metrics-r7.json'
    with (BASE / 'vocal-scoring-r7.log').open('w') as log:
        scored = subprocess.run([sys.executable, str(scorer), '--corpus', str(BASE / 'corpus'),
                                 '--traces', str(traces), '--out', str(metrics)], stdout=log, stderr=subprocess.STDOUT)
    provenance['scoring_exit_code'] = scored.returncode
    if scored.returncode:
        provenance['status'] = 'scoring_failed'; save(); return 1
    assert json.loads(metrics.read_text())['complete_40_clips_4_profiles']
    provenance.update(status='completed', scoring_complete=True, metrics_sha256=sha(metrics))
    save()
    compared = subprocess.run([sys.executable, str(BASE / 'compare_vocal_r6_r7.py')])
    provenance['comparison_exit_code'] = compared.returncode
    save()
    print(json.dumps(provenance, indent=2))
    return compared.returncode

if __name__ == '__main__': raise SystemExit(main())
