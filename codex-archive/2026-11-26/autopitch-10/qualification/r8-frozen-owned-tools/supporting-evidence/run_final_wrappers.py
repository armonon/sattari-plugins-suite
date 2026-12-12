#!/usr/bin/env python3
"""Apply unchanged frozen AU/VST3 functional harnesses to an absolute candidate.
All jobs are sequential, previous output directories are refused, and every
manifest file plus each executed binary is checked before and after the run.
"""
from pathlib import Path
import argparse,datetime,hashlib,json,os,re,subprocess,time

def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()
def verify(candidate,manifest):
 for row in manifest['files']:
  path=(candidate/row['path']).resolve()
  if candidate not in path.parents:raise RuntimeError('manifest path escapes candidate')
  if not path.is_file() or path.stat().st_size!=row['bytes'] or sha(path)!=row['sha256']:
   raise RuntimeError('candidate file differs from manifest: '+row['path'])

def main():
 p=argparse.ArgumentParser(description=__doc__)
 p.add_argument('--candidate',type=Path,required=True)
 p.add_argument('--arch',choices=['arm64','x86_64'],required=True)
 p.add_argument('--out',type=Path,required=True)
 p.add_argument('--audio',type=Path,action='append',default=[],help='Optional local vocal fixture, repeat for multiple files')
 p.add_argument('--select',help='Comma separated exact job names; default all functional modes plus supplied audio')
 a=p.parse_args();q=Path(__file__).resolve().parent;old=q.parents[1]/'autopitch-recovery/qualification';candidate=a.candidate.resolve();out=a.out.resolve()
 if out.exists():p.error('--out must be new')
 manifestpath=candidate/'manifest.json'
 if not manifestpath.is_file():p.error('candidate must already be packaged with manifest.json')
 manifest=json.loads(manifestpath.read_text());verify(candidate,manifest)
 harnesses={'au':(old/'au-recovery-probe-final-v8','00815c92000840d24d4376cdaa274096682a75afe4bc8f29477bda11a61be8b9'),'vst3':(old/'vst3-recovery-probe','04de6246643266e2f50916a2d0d277b8da30eee37b743951ef235e842c91bb74')}
 for path,expected in harnesses.values():
  if sha(path)!=expected:raise RuntimeError('frozen harness changed: '+str(path))
 jobs=[('au-full','au','full',None),('vst3-full','vst3','full',None),('au-stereo-edge','au','stereo-edge',None),('au-switch','au','switch',None),('au-neural','au','neural',None)]
 jobs += [(f'au-file-{i:02d}','au','file',path.resolve()) for i,path in enumerate(a.audio,1)]
 if a.select:
  selected=set(a.select.split(','));unknown=selected-{j[0] for j in jobs}
  if unknown:p.error('unknown selected jobs: '+','.join(sorted(unknown)))
  jobs=[job for job in jobs if job[0] in selected]
 for _,_,_,audio in jobs:
  if audio and not audio.is_file():p.error('audio fixture missing: '+str(audio))
 out.mkdir(parents=True)
 summary={'source_commit':manifest['source_commit'],'candidate':str(candidate),'manifest_sha256':sha(manifestpath),'architecture':a.arch,'complete':False,'results':[],'scope':['Actual AU/VST3 host-API rendering, not MainStage/device validation.','Frozen same-architecture callback/offline parity, state/MIDI/bypass and stereo gates unchanged.','Neural wrapper health alone does not prove inference consumption; use new processor/source contract separately.','File renders are robustness/parity evidence, not a blind listener vote.','Performance observations during these functional runs are contended; use separately coordinated v10 timing.']}
 def save(): (out/'summary.json').write_text(json.dumps(summary,indent=2)+'\n')
 save()
 for name,fmt,mode,audio in jobs:
  relative='bundles/AU/Sattari Auto Pitch.component' if fmt=='au' else 'bundles/VST3/Sattari Auto Pitch.vst3'
  bundle=candidate/relative;exe=bundle/'Contents/MacOS/Sattari Auto Pitch';harness,expected=harnesses[fmt]
  command=['/usr/bin/arch','-'+a.arch,str(harness),str(bundle),mode]
  if audio:
   dest=out/'local-audio';dest.mkdir(exist_ok=True);command += [str(audio),str(dest/name)]
  record={'name':name,'format':fmt,'mode':mode,'architecture':a.arch,'command':command,'started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'plugin_sha256_before':sha(exe),'harness_sha256':sha(harness)}
  if audio:record.update(input=str(audio),input_sha256=sha(audio))
  env={k:v for k,v in os.environ.items() if not k.startswith('DYLD_') and k!='LD_LIBRARY_PATH'};env['AUTOPITCH_REQUIRE_BUNDLED_ONNX']='1';env['SATTARI_SESSION_ID']='autopitch-final-'+a.arch+'-'+name+'-'+out.name
  print('START '+name,flush=True);start=time.monotonic()
  log=out/(name+'.log')
  with log.open('w') as f:
   try:r=subprocess.run(command,stdout=f,stderr=subprocess.STDOUT,env=env,timeout=3600);record['exit_code']=r.returncode
   except subprocess.TimeoutExpired:record['exit_code']=None;record['timed_out']=True
  record['elapsed_seconds']=time.monotonic()-start;record['plugin_sha256_after']=sha(exe);record['unchanged_plugin']=record['plugin_sha256_after']==record['plugin_sha256_before'];record['unchanged_harness']=sha(harness)==expected
  text=log.read_text(errors='replace');matches=re.findall(r'SUMMARY checks=(\d+) failures=(\d+)',text)
  record['summary_lines']=[line for line in text.splitlines() if line.startswith(('SUMMARY','FAIL','ERROR'))]
  if matches:record['checks'],record['failures']=map(int,matches[-1])
  if audio:
   record['input_sha256_after']=sha(audio);record['unchanged_input']=record['input_sha256_after']==record['input_sha256']
   record['outputs']={str(f.relative_to(out)):{'sha256':sha(f),'bytes':f.stat().st_size} for f in sorted((out/'local-audio').glob(name+'-profile*.wav'))}
  record['passed']=record['exit_code']==0 and record['unchanged_plugin'] and record['unchanged_harness'] and bool(matches) and record.get('failures')==0 and (not audio or (record['unchanged_input'] and len(record['outputs'])==4))
  (out/(name+'.json')).write_text(json.dumps(record,indent=2)+'\n');summary['results'].append(record);save()
  print(('PASS ' if record['passed'] else 'FAIL ')+name+f" checks={record.get('checks')} failures={record.get('failures')} elapsed={record['elapsed_seconds']:.2f}s",flush=True)
 verify(candidate,manifest)
 summary.update(complete=True,checks=sum(r.get('checks',0) for r in summary['results']),failures=sum(r.get('failures',0) for r in summary['results']),passed=all(r['passed'] for r in summary['results']),candidate_manifest_unchanged=sha(manifestpath)==summary['manifest_sha256'])
 summary['passed'] &= summary['candidate_manifest_unchanged'];save();print(json.dumps({k:v for k,v in summary.items() if k not in ['results','scope']},indent=2))
 return 0 if summary['passed'] else 1
if __name__=='__main__':raise SystemExit(main())
