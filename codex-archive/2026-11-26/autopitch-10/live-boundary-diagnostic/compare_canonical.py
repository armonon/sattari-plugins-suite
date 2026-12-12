from pathlib import Path
import array,struct,json,math,hashlib
P=Path(__file__).resolve().parent;Q=P.parent/'qualification'
def wav(path):
 raw=path.read_bytes();o=12;fmt=None
 while o+8<=len(raw):
  kind=raw[o:o+4];n=struct.unpack_from('<I',raw,o+4)[0];payload=raw[o+8:o+8+n]
  if kind==b'fmt ':fmt=struct.unpack_from('<HHIIHH',payload)
  if kind==b'data':data=payload
  o+=8+n+(n&1)
 assert fmt[0]==3 and fmt[1]==2 and fmt[2]==48000 and fmt[5]==32,fmt
 vals=array.array('f');vals.frombytes(data)
 return vals,hashlib.sha256(data).hexdigest()
rows=[]
for job,clip in [(1,2),(2,28)]:
 for profile in range(4):
  files=[Q/f'r7-canonical-wrappers-{a}'/'local-audio'/f'au-file-{job:02d}-profile{profile}.wav' for a in ['arm64','x86_64']]
  (x,hx),(y,hy)=[wav(f) for f in files];assert len(x)==len(y)
  for ch in [0,1]:
   xa=x[ch::2];ya=y[ch::2];ds=[abs(a-b) for a,b in zip(xa,ya)];imax=max(range(len(ds)),key=ds.__getitem__)
   row=dict(clip=clip,profile=profile,channel=ch,frames=len(ds),pcm_sha256_arm64=hx,pcm_sha256_x86_64=hy,peak_difference=ds[imax],peak_frame=imax,peak_seconds=imax/48000,rms_difference=math.sqrt(sum(d*d for d in ds)/len(ds)),samples_above_0_01=sum(d>.01 for d in ds),neighborhood=[dict(frame=i,arm64=xa[i],x86_64=ya[i]) for i in range(max(0,imax-2),min(len(ds),imax+3))])
   rows.append(row)
   if ch==0:print(f'clip{clip} profile{profile}: peak{ds[imax]:.9g} frame{imax} rms{row["rms_difference"]:.9g} above.01={row["samples_above_0_01"]}')
result={'scope':'R7 actual AU wrapper renders from identical48kfloat input PCM verified via archived ExtAudioFile readAudio under both architectures. Numerical diagnostic; .01 flag is not a perceptual threshold. No assertion of perceptual equivalence.','canonical_manifest':str(P/'canonical-input-manifest.json'),'reread_verification':str(P/'canonical-reread-verification.json'),'comparisons':rows}
(P/'r7-canonical-crossarch-pcm.json').write_text(json.dumps(result,indent=2)+'\n')
