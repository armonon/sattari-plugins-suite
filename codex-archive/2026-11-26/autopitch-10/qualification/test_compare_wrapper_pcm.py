#!/usr/bin/env python3
"""Independent diagnostic fixtures: channel/frame location, exact equality, stale file and NaN refusal."""
import array,hashlib,json,math,struct,subprocess,sys,tempfile
from pathlib import Path
q=Path(__file__).resolve().parent
with tempfile.TemporaryDirectory(prefix='autopitch-pcm-contract-') as d:
 root=Path(d);summaries={}
 for arch in ['arm64','x86_64']:
  out=root/arch;(out/'local-audio').mkdir(parents=True);outputs={}
  for profile in range(4):
   samples=[.1*math.sin(i*.3) for i in range(40)]
   if arch=='x86_64' and profile==1:samples[13]+=.125
   pcm=array.array('f',samples).tobytes();fmt=struct.pack('<HHIIHH',3,2,48000,384000,8,32);b=b'RIFF'+struct.pack('<I',36+len(pcm))+b'WAVEfmt '+struct.pack('<I',16)+fmt+b'data'+struct.pack('<I',len(pcm))+pcm
   f=out/'local-audio'/f'au-file-01-profile{profile}.wav';f.write_bytes(b);outputs[str(f.relative_to(out))]={'bytes':len(b),'sha256':hashlib.sha256(b).hexdigest()}
  s={'manifest_sha256':'same-package','source_commit':'test-only','architecture':arch,'complete':True,'results':[{'name':'au-file-01','mode':'file','input_sha256':'same-input','plugin_sha256_before':'same-plugin','passed':True,'outputs':outputs}]};summaries[arch]=s;(out/'summary.json').write_text(json.dumps(s))
 def run(name):return subprocess.run([sys.executable,str(q/'compare_wrapper_pcm.py'),'--arm64',str(root/'arm64'),'--x86_64',str(root/'x86_64'),'--out',str(root/name)],capture_output=True,text=True)
 r=run('valid.json');assert r.returncode==0,r.stderr;j=json.loads((root/'valid.json').read_text());rows=j['comparisons'];assert len(rows)==8
 for row in rows:
  if row['profile']==1 and row['channel']==1:assert row['peak_frame']==6 and abs(row['peak_difference']-.125)<1e-7
  else:assert row['peak_difference']==0 and row['rms_difference']==0
 f=root/'x86_64/local-audio/au-file-01-profile0.wav';original=f.read_bytes();f.write_bytes(original+b'changed');r=run('stale.json');assert r.returncode!=0 and 'output changed' in r.stderr
 f.write_bytes(original);bad=bytearray(original);struct.pack_into('<f',bad,44,float('nan'));f.write_bytes(bad);s=summaries['x86_64'];s['results'][0]['outputs']['local-audio/au-file-01-profile0.wav']['sha256']=hashlib.sha256(bad).hexdigest();(root/'x86_64/summary.json').write_text(json.dumps(s));r=run('nan.json');assert r.returncode!=0 and 'nonfinite' in r.stderr
 print(json.dumps({'passed':True,'checks':['exact equality in7channels','known0.125delta atprofile1channel1frame6','stale output rejected','nonfinite PCM rejected']},indent=2))
