#!/usr/bin/env python3
"""Freeze and run R8 only after the parent provides the completed build hash."""
from pathlib import Path
import argparse, csv, datetime, hashlib, json, shutil, subprocess, sys, time

BASE = Path(__file__).resolve().parent
REPO = BASE.parent / 'autopitch-recovery/source'
BUILD = BASE.parent / 'autopitch-recovery/build'

def sha(path): return hashlib.sha256(path.read_bytes()).hexdigest()
def utc(): return datetime.datetime.now(datetime.timezone.utc).isoformat()

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cpu-window-released', action='store_true')
    parser.add_argument('--expected-executable-sha256', required=True)
    parser.add_argument('--expected-commit', default='44c6810f4a0e67e5dc85a2f1c0409e05954ffc24')
    args = parser.parse_args()
    if not args.cpu_window_released:
        parser.error('Requires explicit parent quiet-CPU/smoke release before DSP')
    for name in ['vocal-traces-r8','vocal-metrics-r8.json','vocal-run-provenance-r8.json','vocal-r7-r8-comparison.json','vocal-evaluation-r8.log','vocal-scoring-r8.log']:
        if (BASE / name).exists(): raise RuntimeError('Refusing to overwrite ' + name)
    traces = BASE / 'vocal-traces-r8'
    if traces.exists(): raise RuntimeError('Refusing to overwrite existing R8 traces')
    commit = subprocess.check_output(['git', '-C', str(REPO), 'rev-parse', 'HEAD'], text=True).strip()
    if commit != args.expected_commit: raise RuntimeError('Unexpected frozen R8 source commit')
    if subprocess.check_output(['git', '-C', str(REPO), 'status', '--porcelain'], text=True): raise RuntimeError('Source must be clean')
    built = BUILD / 'AutoPitchVocalEvaluation'
    if sha(built) != args.expected_executable_sha256: raise RuntimeError('Unexpected evaluator build hash')
    exe = BASE / 'qualification/r8-frozen-tools/AutoPitchVocalEvaluation'
    exe.parent.mkdir(parents=True, exist_ok=True)
    if exe.exists():
        if sha(exe) != args.expected_executable_sha256: raise RuntimeError('Conflicting existing frozen copy')
    else: shutil.copy2(built, exe)
    if sha(exe) != args.expected_executable_sha256 or sha(built) != sha(exe):
        raise RuntimeError('Evaluator changed during freeze')
    scorer = REPO / 'scripts/evaluate_autopitch_vocadito.py'
    source = REPO / 'plugins/auto-pitch/tools/auto_pitch_vocal_evaluation.cpp'
    baseline = BASE / 'vocal-metrics-r7.json'
    if sha(baseline) != '780313d3a3e9b8f477e3abf7e2fdf253cc105c1e24e95d0e875a4bac1a14d367':
        raise RuntimeError('R7 baseline metrics changed')
    input_files = [BASE / 'corpus' / 'Audio' / f'vocadito_{i}.wav' for i in range(1,41)] + [BASE / 'corpus' / 'Annotations' / 'F0' / f'vocadito_{i}_f0.csv' for i in range(1,41)]
    input_hashes = {str(p): sha(p) for p in input_files}
    argv = ['/usr/bin/arch', '-arm64', str(exe), str(BASE / 'corpus'), str(traces)]
    provenance = {'status': 'running', 'started_utc': utc(), 'commit': commit,
                  'production_checkpoint': '44c6810f4a0e67e5dc85a2f1c0409e05954ffc24', 'argv': argv, 'binary': str(exe),
                  'sha256_before': sha(exe), 'evaluator_source_sha256': sha(source),
                  'scorer_sha256_before': sha(scorer), 'baseline_metrics_sha256': sha(baseline),
                  'input_hashes_before': input_hashes, 'build_provenance_sha256': sha(BASE / 'build-r8-provenance.json'),
                  'raw_trace_center_schema': 2, 'secondary_center_adjustment_samples': 0,
                  'method': 'Identical fixed settings to R7: all40 native-rate mono WAVs, four profiles, neural off, Alto/Tenor source. Public annotated regression; no tuning or fitted lag.',
                  'expectation': 'R8 detector/control changes may alter traces. Preserve every metric and per-clip decline; no expectation of identical R7 output or automatic quality pass.',
                  'timing_scope': 'Functional evaluation after root scheduling release; any concurrent workloads are permitted only by root. No CPU/device timing claim.',
                  'known_risks': 'Known Studio4/264 and severe harmonic/noise213/576 diagnostic failures remain visible; corpus averages do not erase them.'}
    destination = BASE / 'vocal-run-provenance-r8.json'
    def save(): destination.write_text(json.dumps(provenance, indent=2) + '\n')
    save()
    started = time.monotonic()
    with (BASE / 'vocal-evaluation-r8.log').open('w') as log:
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
    metrics = BASE / 'vocal-metrics-r8.json'
    with (BASE / 'vocal-scoring-r8.log').open('w') as log:
        scored = subprocess.run([sys.executable, str(scorer), '--corpus', str(BASE / 'corpus'),
                                 '--traces', str(traces), '--out', str(metrics)], stdout=log, stderr=subprocess.STDOUT)
    provenance['scoring_exit_code'] = scored.returncode
    if scored.returncode:
        provenance['status'] = 'scoring_failed'; save(); return 1
    assert json.loads(metrics.read_text())['complete_40_clips_4_profiles']
    provenance.update(status='render-and-scoring-complete', scoring_complete=True, metrics_sha256=sha(metrics))
    save()
    compared = subprocess.run([sys.executable, str(BASE / 'compare_vocal_r7_r8.py')])
    provenance['comparison_exit_code'] = compared.returncode
    provenance['status'] = 'completed' if compared.returncode == 0 else 'comparison-failed'
    save()
    print(json.dumps(provenance, indent=2))
    provenance['source_commit_after'] = subprocess.check_output(['git', '-C', str(REPO), 'rev-parse', 'HEAD'], text=True).strip()
    provenance['source_clean_after'] = not subprocess.check_output(['git', '-C', str(REPO), 'status', '--porcelain'], text=True)
    assert provenance['source_commit_after'] == commit and provenance['source_clean_after']
    provenance['all_inputs_unchanged'] = all(sha(Path(p)) == digest for p,digest in input_hashes.items())
    assert provenance['all_inputs_unchanged']
    assert sha(built) == args.expected_executable_sha256 and sha(baseline) == provenance['baseline_metrics_sha256']
    save()
    return compared.returncode

if __name__ == '__main__': raise SystemExit(main())
