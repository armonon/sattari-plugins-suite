#!/usr/bin/env python3
"""Build the separate Ultra/Range diagnostic packet; v11 structure fixtures stay explicit."""
import argparse, datetime, hashlib, json, math, shutil, struct
from pathlib import Path

PRESETS=['natural-ultra','natural-range']
V12_SOURCE='24b25fe4afbfabcde18ded938b66c003f831f3626501269555d0f5a0e11fdc9f'
V12_HARNESS='da7e9114b0143459f9640c423cd26c4ae4816b023cdd20b4e9d1efdc8383bec1'
V12_DRIVER='9c2d3a289426e7f9eff13913818f86011d81ba0ae9bd768e1e39dfba1a0224c0'
V11_PRESETS=['natural-studio','live-extreme','hard-studio']
V11_HARNESS='e8f415f5a78c5a54fc34d1ba9b66a633c1df1bc36c2cb7b73b47536d4446b114'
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
 ap.add_argument('--structure-fixture',action='store_true',help='UI structure test using unchanged, explicitly identified v11 audio; never Ultra/Range render evidence')
 a=ap.parse_args();spec=read(a.spec);out=a.out.resolve();base=a.spec.resolve().parent
 assert not out.exists(),'--out must be a new directory; existing packets are immutable'
 def resolve(s):return (base/Path(s)).resolve()
 selection_path=resolve(spec['selection_manifest']);selection=read(selection_path);selected=selection['selected'];candidates=spec['candidates']
 assert len(candidates)==2 and candidates[0]['label']!=candidates[1]['label']
 assert selection['same_linear_input_gain']==.25 and selection['sample_rate']==48000
 assert len(selected)==2 and len({x['track_id'] for x in selected})==2
 fixture=a.structure_fixture
 if fixture:
  assert spec.get('prototype') is True and spec.get('structure_fixture') is True
  HARNESS=V11_HARNESS; source_presets=V11_PRESETS[:2]; all_presets=V11_PRESETS
  source_sha='62d4f07f772fea9334b230e044e01d314f968a2dbf3505ff2967a4173107a5f2'
  harness_manifest=None
 else:
  assert not spec.get('structure_fixture',False), 'fixture spec requires explicit --structure-fixture'
  assert selection['presets']==PRESETS and {x['track_id'] for x in selected}=={2,28}
  harness_manifest=resolve(selection['harness_manifest']);hm=read(harness_manifest)
  assert hm['status']=='frozen compiled renderer' and hm['version']=='v12-listening-epoch'
  assert hm['source_sha256']==V12_SOURCE and hm['binary_sha256']==V12_HARNESS and hm['driver_sha256']==V12_DRIVER and hm['mode']=='listening-epoch'
  assert hm['presets']==PRESETS and hm['output_wavs_per_input']==5
  assert sha(harness_manifest.parent/'au-listening-probe-v12')==hm['binary_sha256']
  assert sha(harness_manifest.parent/'au-listening-probe-v12.mm')==hm['source_sha256']
  assert sha(harness_manifest.parent/'run_listening_epoch_v12.py')==V12_DRIVER
  HARNESS=hm['binary_sha256'];source_sha=hm['source_sha256'];source_presets=PRESETS;all_presets=PRESETS
 audio_presets=dict(zip(PRESETS,source_presets))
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
   assert r['harness_source_sha256']==source_sha
   if not fixture:
    assert r['renderer_manifest_sha256']==sha(harness_manifest) and r['driver_sha256']==V12_DRIVER
    assert r['canonical_input']['canonical_sha256']==meta['input_sha256']
    assert r['command'][4]=='listening-epoch'
   assert r['input_provenance']['license']=='CC-BY-4.0'
   details=r['details'];renders={};settings=[]
   for line in details:
    if line.startswith('LISTENING_RENDER '):
     values=dict(t.split('=',1) for t in line.split()[1:]);renders[values['preset']]=values
    if line.startswith('LISTENING_PARAMETERS '):settings.append(line)
   assert len(settings)==len(all_presets) and all('input_gain_linear=.25 offline=1' in x for x in settings)
   assert set(renders)==set(all_presets)
   if not fixture:
    expected={'style_index':'0','sound_source':'Wide','scale':'Chromatic','amount_plain':'0.85','speed_plain':'0.35','humanize_plain':'0.35','preserve_vibrato_plain':'0.50','do_no_harm':'1','formant_preserve':'1','neural':'0','output_gain_db':'0','reference_hz':'440','midi_target':'0','auto_key':'0','song_follow':'0','input_gain_linear':'.25','offline':'1','block':'64'}
    for index,line in enumerate(settings):
     values=dict(t.split('=',1) for t in line.split()[1:])
     assert values['preset']==str(index+3) and all(values[k]==v for k,v in expected.items()), 'diagnostic settings differ from preregistration'
     assert int(renders[PRESETS[index]]['profile'])==index+2
   settings=settings[:2]
   payloads={}
   for filename,record in r['outputs'].items():
    assert '/' not in filename and filename.endswith('.wav')
    f=rp.parent/filename;assert sha(f)==record['sha256'],f
    payloads[filename],frames=wav(f);assert frames==record['frames']
    assert math.isfinite(record['peak']) and 0<record['peak']<.999
    maximum_peak=max(maximum_peak,record['peak'])
   expected_outputs={'render-dry.wav'} | {f'render-{p}{suffix}.wav' for p in all_presets for suffix in ['', '-raw']}
   assert set(payloads)==expected_outputs
   for preset in all_presets:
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
 out.mkdir(parents=True);(out/'INCOMPLETE').write_text('Packet assembly has not completed.\n');(out/'audio').mkdir();(out/'evidence').mkdir();trials=[];copied={}
 def copy_checked(source,target,expected):
  shutil.copy2(source,target);assert sha(target)==expected,'copied bytes changed'
 for meta in selected:
  clip=meta['track_id'];first=manifests[(candidates[0]['label'],clip)];dry=f'audio/clip-{clip:02d}-dry.wav';copy_checked(first['path'].parent/'render-dry.wav',out/dry,first['record']['outputs']['render-dry.wav']['sha256'])
  for preset in PRESETS:
   audio_preset=audio_presets[preset]
   tid=f'clip-{clip:02d}-{preset}';swap=int(hashlib.sha256((spec['seed']+'\0'+tid).encode()).hexdigest(),16)%2
   order=candidates[::-1] if swap else candidates
   trial={'id':tid,'clip':clip,'metadata':meta,'preset':preset,'source_audio_preset':audio_preset,'structure_fixture':fixture,'dry':dry,'sample_rate':48000,'frames':first['record']['outputs']['render-dry.wav']['frames'],'settings':first['settings'][PRESETS.index(preset)],'versions':{}}
   for letter,c in zip('AB',order):
    m=manifests[(c['label'],clip)];sources={}
    for kind,suffix in [('aligned',''),('raw','-raw')]:
     name=f'audio/{tid}-{letter}-{kind}.wav';original=m['path'].parent/f'render-{audio_preset}{suffix}.wav';copy_checked(original,out/name,m['record']['outputs'][original.name]['sha256']);sources[kind]=name
    v=dict(next(i for i in identities if i['label']==c['label']));v.update(sources);v.update(latency_samples=int(m['renders'][audio_preset]['latency_samples']),latency_ms=float(m['renders'][audio_preset]['latency_ms']));trial['versions'][letter]=v
   trials.append(trial)
 for idx,item in enumerate(inputs):copy_checked(Path(item['path']),out/f'evidence/render-manifest-{idx:02d}.json',item['sha256'])
 shutil.copy2(selection_path,out/'evidence/selection-plan.json');shutil.copy2(a.spec,out/'evidence/input-spec.json')
 provenance=next(iter(manifests.values()))['record']['input_provenance']
 data={'schema':1,'title':spec.get('title','Auto Pitch listening review'),'prototype':spec.get('prototype',True),'seed':spec['seed'],'selection_scope':selection['scope'],'selection_rule':selection['rule'],'provenance':provenance,'trials':trials,'max_gain_db':min(12,math.floor(20*math.log10(.95/maximum_peak)*10)/10),'maximum_source_peak':maximum_peak,'common_input_gain':.25,'harness_sha256':HARNESS,'harness_source_sha256':source_sha,'structure_fixture':fixture,'source_audio_presets':audio_presets,'diagnostic_scope':'Separate known-boundary diagnostic; main15-trial protocol unchanged; no listener verdict'}
 assets=Path(__file__).resolve().parent/'listening-epoch-packet-assets'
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
 if fixture:
  (out/'STRUCTURE-FIXTURE-ONLY.txt').write_text('This packet tests generator/transport structure with unchanged v11 Studio and Extreme recordings. It contains NO Ultra/Range renders and NO listener verdict. Source manifests, audio preset names, and displayed settings retain their original identities.\n')
  with (out/'README.txt').open('a') as f:f.write('STRUCTURE FIXTURE ONLY: audio is original v11 Studio/Extreme, not Ultra/Range. No ratings or final delivery.\n')
 files=[{'path':str(p.relative_to(out)),'bytes':p.stat().st_size,'sha256':sha(p)} for p in sorted(out.rglob('*')) if p.is_file() and p.name!='INCOMPLETE']
 result={'status':'prototype material; no listener verdict' if data['prototype'] else 'listening material; no listener verdict','created_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'packet_id':data['packet_id'],'spec_sha256':sha(a.spec),'generator_sha256':sha(Path(__file__)),'input_manifests':inputs,'candidate_identities':identities,'trial_count':len(trials),'structure_fixture':fixture,'source_audio_presets':audio_presets,'files':files}
 (out/'packet-manifest.json').write_text(json.dumps(result,indent=2)+'\n');(out/'INCOMPLETE').unlink();print(json.dumps({'out':str(out),'packet_id':data['packet_id'],'trials':len(trials),'files':len(files),'max_gain_db':data['max_gain_db']}))
if __name__=='__main__':main()
