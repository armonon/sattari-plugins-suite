#!/usr/bin/env python3
"""Run the frozen paired realtime evaluation only after the CPU window is released."""
from pathlib import Path
import argparse,datetime,hashlib,json,subprocess,time
HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[3]
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def corpus_hashes():
 corpus=ROOT/'work/autopitch-10/corpus'
 paths=[corpus/'Audio'/f'vocadito_{i}.wav' for i in range(1,41)]+[corpus/'Annotations/F0'/f'vocadito_{i}_f0.csv' for i in range(1,41)]
 return {str(path.relative_to(corpus)):sha(path) for path in paths}
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--cpu-window-released',action='store_true');args=p.parse_args()
 if not args.cpu_window_released:p.error('Parent CPU-window release required before the paced stream')
 build=json.loads((HERE/'build-provenance.json').read_text());pins=json.loads((HERE/'identity-pins.json').read_text());assert build['identity_pins_sha256']==sha(HERE/'identity-pins.json') and build['source_commit']==pins['source_commit'];binary=HERE/'frozen/evaluation';assert sha(binary)==build['binary_sha256']
 assert sha(HERE/'realtime_neural_vocal_evaluation.cpp')==build['harness_sha256']
 for item in build['frozen_inputs'].values():assert sha(Path(item['frozen']))==item['sha256']
 traces=HERE/'traces';assert not traces.exists(),'Refusing to overwrite traces'
 argv=[str(binary),str(ROOT/'work/autopitch-10/corpus'),str(traces)]
 record={'status':'running','corpus_hashes_before':corpus_hashes(),'identity_pins_sha256':sha(HERE/'identity-pins.json'),'started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'source_commit':build['source_commit'],'binary_sha256_before':sha(binary),'build_provenance_sha256':sha(HERE/'build-provenance.json'),'plan_sha256':sha(HERE/'plan.json'),'argv':argv,'timing_scope':'Paced command-line paired actual processors; no DAW/device performance qualification. Absolute source-clock scheduling; lateness and catch-up retained.','scorer_sha256_before':sha(HERE/'score_causal.py')}
 (HERE/'run-provenance.json').write_text(json.dumps(record,indent=2)+'\n');start=time.monotonic()
 with (HERE/'run.log').open('w') as f:r=subprocess.run(argv,stdout=f,stderr=subprocess.STDOUT)
 record.update(status='render-complete' if r.returncode==0 else 'render-failed',render_exit_code=r.returncode,total_wall_seconds=time.monotonic()-start,completed_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),binary_sha256_after=sha(binary))
 record['corpus_hashes_after']=corpus_hashes()
 record['corpus_unchanged']=record['corpus_hashes_before']==record['corpus_hashes_after']
 if not record['corpus_unchanged']:record['status']='invalidated-corpus-changed'
 assert record['binary_sha256_before']==record['binary_sha256_after']
 for item in build['frozen_inputs'].values():assert sha(Path(item['frozen']))==item['sha256']
 (HERE/'run-provenance.json').write_text(json.dumps(record,indent=2)+'\n')
 if not record['corpus_unchanged']:raise RuntimeError('Corpus changed; provenance preserved; refusing comparable scoring')
 if r.returncode:return r.returncode
 record['scoring']={}
 for mode in ['off','on']:
  command=['python3',str(HERE/'score_causal.py'),'--corpus',str(ROOT/'work/autopitch-10/corpus'),'--traces',str(traces/mode),'--out',str(HERE/('metrics-'+mode+'.json')),'--neural',mode]
  with (HERE/('score-'+mode+'.log')).open('w') as f:s=subprocess.run(command,stdout=f,stderr=subprocess.STDOUT)
  record['scoring'][mode]={'exit_code':s.returncode}
  if s.returncode:record['status']='scoring-failed';break
  metrics=json.loads((HERE/('metrics-'+mode+'.json')).read_text());assert metrics['complete_40_clips_2_profiles'];record['scoring'][mode]['metrics_sha256']=sha(HERE/('metrics-'+mode+'.json'))
 else:record['status']='render-and-scoring-complete'
 record['scorer_sha256_after']=sha(HERE/'score_causal.py');assert record['scorer_sha256_before']==record['scorer_sha256_after']
 (HERE/'run-provenance.json').write_text(json.dumps(record,indent=2)+'\n');print(record['status'])
 return 0 if record['status']=='render-and-scoring-complete' else 1
if __name__=='__main__':raise SystemExit(main())
