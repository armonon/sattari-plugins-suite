#!/usr/bin/env python3
"""Run the fixed R6 corpus evaluation only after the parent signals build-ready."""
from pathlib import Path
import argparse, csv, datetime, hashlib, json, subprocess, sys, time

BASE = Path(__file__).resolve().parent
REPO = BASE.parent / 'autopitch-recovery/source'
BUILD = BASE.parent / 'autopitch-recovery/build'

def sha(path): return hashlib.sha256(path.read_bytes()).hexdigest()
def utc(): return datetime.datetime.now(datetime.timezone.utc).isoformat()

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--execute-after-build-ready', action='store_true')
    args=parser.parse_args()
    if not args.execute_after_build_ready:
        parser.error('Requires explicit --execute-after-build-ready; preparation does not run DSP')
    traces=BASE/'vocal-traces-r6'
    if traces.exists(): raise RuntimeError('Refusing to overwrite existing R6 traces')
    commit=subprocess.check_output(['git','-C',str(REPO),'rev-parse','HEAD'],text=True).strip()
    if not commit.startswith('f683c2f'): raise RuntimeError('Unexpected frozen R6 source commit')
    exe=BASE/'qualification/r6-frozen-tools/AutoPitchVocalEvaluation'
    if sha(exe)!='f926565cf9b55c039212771690ee5fb985857bad1ae65ca0f678f36061202f06':
        raise RuntimeError('Frozen R6 evaluator hash does not match parent build-ready record')
    scorer=REPO/'scripts/evaluate_autopitch_vocadito.py'
    source=REPO/'plugins/auto-pitch/tools/auto_pitch_vocal_evaluation.cpp'
    baseline=BASE/'vocal-metrics.json'
    if sha(baseline)!='58962c0e55888e7875d007c8fee5fcbef7dc8c6d8a282f143d79d6fe084284ca':
        raise RuntimeError('R5 metrics changed from recorded immutable baseline')
    argv=['/usr/bin/arch','-arm64',str(exe),str(BASE/'corpus'),str(traces)]
    provenance={'status':'running','started_utc':utc(),'commit':commit,'production_dsp_commit':'d2a2e9f','argv':argv,
                'binary':str(exe),'sha256_before':sha(exe),'evaluator_source_sha256':sha(source),
                'scorer_sha256_before':sha(scorer),'baseline_metrics_sha256':sha(baseline),
                'raw_trace_center_schema':2,'secondary_center_adjustment_samples':0,
                'method':'Same fixed actual-processor defaults as R5; all40 native-rate mono WAVs ×4 profiles; neural off; source default Alto/Tenor. Public annotated regression; no tuning, fitted lag, or exclusions from primary metrics.',
                'timing_scope':'Functional run under possible contention; no callback/CPU performance claim.',
                'known_independent_regressions':'Two new96k Extreme-fast heavy-noise generalization failures remain visible in vocal-diagnostics/generalization-r5-r6-comparison.json.'}
    dest=BASE/'vocal-run-provenance-r6.json'
    def save(): dest.write_text(json.dumps(provenance,indent=2)+'\n')
    save(); started=time.monotonic()
    with (BASE/'vocal-evaluation-r6.log').open('w') as log:
        render=subprocess.run(argv,stdout=log,stderr=subprocess.STDOUT)
    provenance.update(exit_code=render.returncode,wall_seconds=time.monotonic()-started,
                      completed_utc=utc(),sha256_after=sha(exe),scorer_sha256_after=sha(scorer))
    provenance['binary_unchanged']=provenance['sha256_after']==provenance['sha256_before']
    if render.returncode or not provenance['binary_unchanged']:
        provenance['status']='render_failed_or_binary_changed';save();return 1
    manifest=list(csv.DictReader((traces/'manifest.csv').open()))
    expected={(f'vocadito_{i}',p) for i in range(1,41) for p in ['Studio','Extreme','Ultra','Range']}
    assert len(manifest)==160 and {(r['clip'],r['profile']) for r in manifest}==expected
    assert {r['center_schema'] for r in manifest}=={'2'}
    assert all(r['finite']=='1' and float(r['output_peak'])>0 for r in manifest)
    provenance.update(renders=160,all_renders_finite=True,all_renders_nonzero=True,
                      manifest_sha256=sha(traces/'manifest.csv'))
    metrics=BASE/'vocal-metrics-r6.json'
    with (BASE/'vocal-scoring-r6.log').open('w') as log:
        scored=subprocess.run([sys.executable,str(scorer),'--corpus',str(BASE/'corpus'),
                               '--traces',str(traces),'--out',str(metrics)],stdout=log,stderr=subprocess.STDOUT)
    provenance['scoring_exit_code']=scored.returncode
    if scored.returncode:
        provenance['status']='scoring_failed';save();return 1
    m=json.loads(metrics.read_text());assert m['complete_40_clips_4_profiles']
    provenance.update(status='completed',scoring_complete=True,metrics_sha256=sha(metrics))
    save()
    subprocess.run([sys.executable,str(BASE/'compare_vocal_r5_r6.py')],check=True)
    print(json.dumps(provenance,indent=2))
    return 0

if __name__=='__main__':raise SystemExit(main())
