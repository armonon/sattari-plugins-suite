#!/usr/bin/env python3
"""Render three fixed listening presets through an exact packaged AU; no installation."""
from pathlib import Path
import argparse,array,datetime,hashlib,json,os,struct,subprocess,time

def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def floats(p):
 b=p.read_bytes();pos=12;fmt=None
 while pos+8<=len(b):
  tag,n=struct.unpack_from('<4sI',b,pos);begin=pos+8
  if tag==b'fmt ':fmt=struct.unpack_from('<HHIIHH',b,begin)
  if tag==b'data':
   assert fmt and fmt[0]==3 and fmt[1]==2 and fmt[2]==48000 and fmt[-1]==32
   a=array.array('f');a.frombytes(b[begin:begin+n]);return a
  pos=begin+n+(n%2)
 raise ValueError('no float WAV payload')
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--bundle',type=Path,required=True);p.add_argument('--input',type=Path,required=True);p.add_argument('--out',type=Path,required=True);p.add_argument('--seconds',type=float,default=20);p.add_argument('--arch',choices=['arm64','x86_64'],default='arm64');p.add_argument('--provenance',type=Path)
 a=p.parse_args();q=Path(__file__).resolve().parent;out=a.out.resolve();bundle=a.bundle.resolve();source=a.input.resolve()
 if out.exists():p.error('--out must be new')
 if not source.is_file():p.error('input audio missing')
 if not 0<a.seconds<=120:p.error('maximum seconds must be0..120')
 out.mkdir(parents=True);h=q/'au-listening-probe-v11';cpp=q/'au-listening-probe-v11.mm';exe=bundle/'Contents/MacOS/Sattari Auto Pitch'
 command=['/usr/bin/arch','-'+a.arch,str(h),str(bundle),'listening',str(source),str(out/'render'),str(a.seconds)]
 env={k:v for k,v in os.environ.items() if not k.startswith('DYLD_') and k!='LD_LIBRARY_PATH'};env['AUTOPITCH_REQUIRE_BUNDLED_ONNX']='1';env['SATTARI_SESSION_ID']='autopitch-listening-'+out.name
 record={'started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'command':command,'source_path':str(source),'source_sha256':sha(source),'plugin_sha256_before':sha(exe),'harness_sha256':sha(h),'harness_source_sha256':sha(cpp),'scope':'Fixed evaluation presets; not a blinded listener verdict or preferred settings claim. Same0.25linear input gain for every candidate/preset; no individual loudness normalization.'}
 if a.provenance:record['input_provenance']=json.loads(a.provenance.read_text())
 (out/'manifest.json').write_text(json.dumps(record,indent=2)+'\n')
 start=time.monotonic()
 with (out/'run.log').open('w') as log:r=subprocess.run(command,stdout=log,stderr=subprocess.STDOUT,env=env,timeout=1800)
 record.update(exit_code=r.returncode,elapsed_seconds=time.monotonic()-start,plugin_sha256_after=sha(exe));record['plugin_unchanged']=record['plugin_sha256_after']==record['plugin_sha256_before']
 lines=(out/'run.log').read_text(errors='replace').splitlines();record['details']=[x for x in lines if x.startswith(('LISTENING_','SUMMARY','FAIL','ERROR'))]
 outputs={}
 for f in sorted(out.glob('*.wav')):
  samples=floats(f);outputs[f.name]={'sha256':sha(f),'frames':len(samples)//2,'peak':max(map(abs,samples))}
 record['outputs']=outputs
 for line in lines:
  if line.startswith('LISTENING_RENDER '):
   fields=dict(token.split('=',1) for token in line.split()[1:]);name=fields['preset'];delay=int(fields['latency_samples']);raw=floats(out/f'render-{name}-raw.wav');aligned=floats(out/f'render-{name}.wav')
   assert raw[delay*2:delay*2+len(aligned)]==aligned,'reported PDC trimming mismatch'
 record['passed']=r.returncode==0 and record['plugin_unchanged'] and len(outputs)==7
 (out/'manifest.json').write_text(json.dumps(record,indent=2)+'\n')
 print(json.dumps({'out':str(out),'passed':record['passed'],'details':record['details'],'outputs':outputs},indent=2))
 return 0 if record['passed'] else 1
if __name__=='__main__':raise SystemExit(main())
