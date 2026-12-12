#!/usr/bin/env python3
"""Cross-architecture PCM diagnostics; no invented perceptual-equivalence score."""
from pathlib import Path
import argparse,array,hashlib,json,math,struct

def pcm(path):
 b=path.read_bytes();pos=12;fmt=None
 while pos+8<=len(b):
  tag,n=struct.unpack_from('<4sI',b,pos);start=pos+8
  if tag==b'fmt ':fmt=struct.unpack_from('<HHIIHH',b,start)
  if tag==b'data':
   assert fmt and fmt[0]==3 and fmt[1]==2 and fmt[2]==48000 and fmt[-1]==32
   raw=b[start:start+n];a=array.array('f');a.frombytes(raw);assert a and len(a)%2==0 and all(math.isfinite(v) for v in a),'nonfinite or malformed PCM';return a,hashlib.sha256(raw).hexdigest()
  pos=start+n+(n%2)
 raise RuntimeError('missing float PCM')
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--arm64',type=Path,required=True);p.add_argument('--x86_64',type=Path,required=True);p.add_argument('--out',type=Path,required=True);a=p.parse_args()
 if a.out.exists():p.error('--out must be new')
 sa=json.loads((a.arm64/'summary.json').read_text());sb=json.loads((a.x86_64/'summary.json').read_text());assert sa['manifest_sha256']==sb['manifest_sha256'];assert sa['architecture']=='arm64' and sb['architecture']=='x86_64';assert sa['complete'] and sb['complete']
 ar={r['name']:r for r in sa['results'] if r['mode']=='file'};br={r['name']:r for r in sb['results'] if r['mode']=='file'};assert ar and set(ar)==set(br)
 records=[]
 for job in sorted(ar):
  assert ar[job]['input_sha256']==br[job]['input_sha256'];assert ar[job]['passed'] and br[job]['passed'];assert ar[job]['plugin_sha256_before']==br[job]['plugin_sha256_before']
  for profile in range(4):
   name=f'{job}-profile{profile}.wav'
   for folder,record in [(a.arm64,ar[job]),(a.x86_64,br[job])]:
    f=folder/'local-audio'/name;expected=record['outputs']['local-audio/'+name];assert f.stat().st_size==expected['bytes'] and hashlib.sha256(f.read_bytes()).hexdigest()==expected['sha256'],'output changed after wrapper run'
   x,hx=pcm(a.arm64/'local-audio'/name);y,hy=pcm(a.x86_64/'local-audio'/name);assert len(x)==len(y)
   for ch in range(2):
    peak=0.;at=0;ss=0.;energyA=0.;energyB=0.;over=0
    for i in range(ch,len(x),2):
     delta=abs(x[i]-y[i]);ss+=delta*delta;energyA+=x[i]*x[i];energyB+=y[i]*y[i];over+=delta>.01
     if delta>peak:peak=delta;at=i//2
    n=len(x)//2
    record={'fixture':job,'input_sha256':ar[job]['input_sha256'],'profile':profile,'channel':ch,'frames':n,'pcm_sha256_arm64':hx,'pcm_sha256_x86_64':hy,'peak_difference':peak,'peak_frame':at,'peak_seconds':at/48000,'rms_difference':math.sqrt(ss/n),'rms_arm64':math.sqrt(energyA/n),'rms_x86_64':math.sqrt(energyB/n),'samples_difference_above_0_01':over,'peak_neighborhood':[{'frame':j,'arm64':x[j*2+ch],'x86_64':y[j*2+ch]} for j in range(max(0,at-2),min(n,at+3))]}
    if n>801263 and profile==1 and ch==1:record['previous_outlier_frame801263']={'arm64':x[801263*2+1],'x86_64':y[801263*2+1],'difference':abs(x[801263*2+1]-y[801263*2+1])}
    records.append(record)
 result={'source_commit':sa['source_commit'],'manifest_sha256':sa['manifest_sha256'],'scope':'Same source-file bytes and requested package. ExtAudioFile decoding/resampling happens separately in each architecture; matching original input hashes does not establish decoded PCM identity. Treat differences as complete decode-plus-plugin-path observations unless a separate canonical-PCM proof is supplied. Numerical diagnostics only; difference>.01 is a visible flag, not a hearing-based threshold. Prior known issue pertains specifically to the previously canonical48kfloat factory-vocal02 fixture.','comparisons':records}
 a.out.write_text(json.dumps(result,indent=2)+'\n');print(json.dumps({'comparisons':len(records),'max_peak_difference':max(r['peak_difference'] for r in records),'out':str(a.out)},indent=2))
if __name__=='__main__':main()
