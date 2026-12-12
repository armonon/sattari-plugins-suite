#!/usr/bin/env python3
"""Build an offline, local-only A/B packet from explicitly named frozen v11 renders."""
import argparse, datetime, hashlib, json, math, shutil, struct
from pathlib import Path

PRESETS=['natural-studio','live-extreme','hard-studio']
HARNESS='e8f415f5a78c5a54fc34d1ba9b66a633c1df1bc36c2cb7b73b47536d4446b114'
def sha(p):
 h=hashlib.sha256()
 with p.open('rb') as f:
  for b in iter(lambda:f.read(1024*1024),b''):h.update(b)
 return h.hexdigest()
def read(p):return json.loads(p.read_text())
def wav(p):
 b=p.read_bytes(); assert b[:4]==b'RIFF' and b[8:12]==b'WAVE',p
 i=12;fmt=None;payload=None
 while i+8<=len(b):
  tag,n=struct.unpack_from('<4sI',b,i);start=i+8
  if tag==b'fmt ':fmt=struct.unpack_from('<HHIIHH',b,start)
  if tag==b'data':payload=b[start:start+n]
  i=start+n+n%2
 assert fmt and fmt[0:3]==(3,2,48000) and fmt[-1]==32 and payload is not None,p
 return payload,len(payload)//8

def main():
 ap=argparse.ArgumentParser(description=__doc__);ap.add_argument('--spec',type=Path,required=True);ap.add_argument('--out',type=Path,required=True)
 a=ap.parse_args();spec=read(a.spec);out=a.out.resolve();base=a.spec.resolve().parent
 assert not out.exists(),'--out must be a new directory; existing packets are immutable'
 def resolve(s):return (base/Path(s)).resolve()
 selection_path=resolve(spec['selection_manifest']);selection=read(selection_path);selected=selection['selected'];candidates=spec['candidates']
 assert len(candidates)==2 and candidates[0]['label']!=candidates[1]['label']
 assert selection['same_linear_input_gain']==.25 and selection['sample_rate']==48000
 manifests={};identities=[];inputs=[];maximum_peak=0
 for c in candidates:
  p=resolve(c['package_manifest']);j=read(p)
  for item in j['files']:
   f=(p.parent/item['path']).resolve();assert f.is_relative_to(p.parent.resolve()),'manifest escaped package';assert f.stat().st_size==item['bytes'] and sha(f)==item['sha256'],f
  au=next(x for x in j['files'] if x['path']=='bundles/AU/Sattari Auto Pitch.component/Contents/MacOS/Sattari Auto Pitch')
  identities.append({'label':c['label'],'plugin_sha256':au['sha256'],'source_commit':j['source_commit'],'package_manifest_sha256':sha(p)})
  assert set(c['render_manifests'])=={str(x['track_id']) for x in selected},'exact preregistered clip set required'
  for meta in selected:
   clip=meta['track_id'];rp=resolve(c['render_manifests'][str(clip)]);r=read(rp)
   assert r['passed'] and r['exit_code']==0 and r['plugin_unchanged']
   assert r['harness_sha256']==HARNESS and r['plugin_sha256_before']==au['sha256']==r['plugin_sha256_after']
   assert r['source_sha256']==meta['input_sha256']
   assert r['input_provenance']['license']=='CC-BY-4.0'
   details=r['details'];renders={};settings=[]
   for line in details:
    if line.startswith('LISTENING_RENDER '):
     values=dict(t.split('=',1) for t in line.split()[1:]);renders[values['preset']]=values
    if line.startswith('LISTENING_PARAMETERS '):settings.append(line)
   assert len(settings)==3 and all('input_gain_linear=.25 offline=1' in x for x in settings)
   payloads={}
   for filename,record in r['outputs'].items():
    assert '/' not in filename and filename.endswith('.wav')
    f=rp.parent/filename;assert sha(f)==record['sha256'],f
    payloads[filename],frames=wav(f);assert frames==record['frames']
    assert math.isfinite(record['peak']) and 0<record['peak']<.999
    maximum_peak=max(maximum_peak,record['peak'])
   assert len(payloads)==7
   for preset in PRESETS:
    aligned=payloads[f'render-{preset}.wav'];raw=payloads[f'render-{preset}-raw.wav'];delay=int(renders[preset]['latency_samples'])*8
    assert aligned==raw[delay:delay+len(aligned)],'PDC trim must be exact'
   manifests[(c['label'],clip)]={'path':rp,'record':r,'settings':settings,'renders':renders}
   inputs.append({'path':str(rp),'sha256':sha(rp)})
 for meta in selected:
  x,y=[manifests[(c['label'],meta['track_id'])] for c in candidates]
  assert x['settings']==y['settings'],'A/B settings differ'
  assert x['record']['outputs']['render-dry.wav']==y['record']['outputs']['render-dry.wav'],'dry references differ'
  assert x['record']['input_provenance']==y['record']['input_provenance'],'provenance differs'
 # Every validation above occurs before creating the packet.
 out.mkdir(parents=True);(out/'audio').mkdir();(out/'evidence').mkdir();trials=[];copied={}
 for meta in selected:
  clip=meta['track_id'];first=manifests[(candidates[0]['label'],clip)];dry=f'audio/clip-{clip:02d}-dry.wav';shutil.copy2(first['path'].parent/'render-dry.wav',out/dry)
  for preset in PRESETS:
   tid=f'clip-{clip:02d}-{preset}';swap=int(hashlib.sha256((spec['seed']+'\0'+tid).encode()).hexdigest(),16)%2
   order=candidates[::-1] if swap else candidates
   trial={'id':tid,'clip':clip,'metadata':meta,'preset':preset,'dry':dry,'sample_rate':48000,'frames':first['record']['outputs']['render-dry.wav']['frames'],'settings':first['settings'][PRESETS.index(preset)],'versions':{}}
   for letter,c in zip('AB',order):
    m=manifests[(c['label'],clip)];sources={}
    for kind,suffix in [('aligned',''),('raw','-raw')]:
     name=f'audio/{tid}-{letter}-{kind}.wav';original=m['path'].parent/f'render-{preset}{suffix}.wav';shutil.copy2(original,out/name);sources[kind]=name
    v=dict(next(i for i in identities if i['label']==c['label']));v.update(sources);v.update(latency_samples=int(m['renders'][preset]['latency_samples']),latency_ms=float(m['renders'][preset]['latency_ms']));trial['versions'][letter]=v
   trials.append(trial)
 for idx,item in enumerate(inputs):shutil.copy2(item['path'],out/f'evidence/render-manifest-{idx:02d}.json')
 shutil.copy2(selection_path,out/'evidence/selection-plan.json');shutil.copy2(a.spec,out/'evidence/input-spec.json')
 provenance=next(iter(manifests.values()))['record']['input_provenance']
 data={'schema':1,'title':spec.get('title','Auto Pitch listening review'),'prototype':spec.get('prototype',True),'seed':spec['seed'],'selection_scope':selection['scope'],'selection_rule':selection['rule'],'provenance':provenance,'trials':trials,'max_gain_db':min(12,math.floor(20*math.log10(.95/maximum_peak)*10)/10),'maximum_source_peak':maximum_peak,'common_input_gain':.25,'harness_sha256':HARNESS}
 assets=Path(__file__).resolve().parent/'listening-packet-assets'
 data['interface_sha256']={name:sha(assets/name) for name in ['index.html','packet.js','packet.css','serve.py']}
 data['asset_urls']={name:name+'?v='+data['interface_sha256'][name] for name in ['packet.js','packet.css']}
 data['packet_id']=hashlib.sha256(json.dumps(data,sort_keys=True).encode()).hexdigest()
 html=(assets/'index.html').read_text().replace('@@PACKET_JSON@@',json.dumps(data).replace('<','\\u003c'))
 html=html.replace('@@PACKET_JS_URL@@',data['asset_urls']['packet.js']).replace('@@PACKET_CSS_URL@@',data['asset_urls']['packet.css'])
 assert '@@PACKET_' not in html
 (out/'index.html').write_text(html)
 for name in ['packet.js','packet.css','serve.py']:shutil.copy2(assets/name,out/name)
 (out/'start-server.command').write_text('#!/bin/zsh\ncd -- "${0:A:h}"\nexec /usr/bin/python3 serve.py\n');(out/'start-server.command').chmod(0o755)
 (out/'ATTRIBUTION.txt').write_text(f"{provenance['attribution']}\n{provenance['license']}\n{provenance['url']}\nhttps://creativecommons.org/licenses/by/4.0/\nChanges: first up to20seconds, resampled to48kHz, common gain0.25, processed by Auto Pitch, raw and reported-PDC-trimmed variants.\n")
 (out/'README.txt').write_text('Local technical listening review. No audio is uploaded.\nDouble-click start-server.command, then open the printed localhost URL. Stop with Control-C.\nDefault is reported-PDC-aligned audio; Raw keeps reported delay and1second tail.\nAll presets were offline renders; this cannot establish live MainStage latency, deadline reliability or subjective quality. Browser output may resample.\nA/B order is deterministic per clip/preset, UI blind only (identity exists in the local HTML/evidence). Record before revealing. Reveal state and later edits are included in feedback export.\nOne shared playback gain applies to A/B/dry. No per-file normalization or limiter. Default0dB.\nFeedback autosave is tied to this browser and localhost port8766. Keep both unchanged to resume; export JSON before closing. Changing --port or private browsing/storage policies can make autosave inaccessible.\nThis is public regression material, not an independent blind corpus.\n')
 files=[{'path':str(p.relative_to(out)),'bytes':p.stat().st_size,'sha256':sha(p)} for p in sorted(out.rglob('*')) if p.is_file()]
 result={'status':'prototype material; no listener verdict' if data['prototype'] else 'listening material; no listener verdict','created_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'packet_id':data['packet_id'],'spec_sha256':sha(a.spec),'generator_sha256':sha(Path(__file__)),'input_manifests':inputs,'candidate_identities':identities,'trial_count':len(trials),'files':files}
 (out/'packet-manifest.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps({'out':str(out),'packet_id':data['packet_id'],'trials':len(trials),'files':len(files),'max_gain_db':data['max_gain_db']}))
if __name__=='__main__':main()
