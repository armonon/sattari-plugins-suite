from pathlib import Path
import argparse,json,re
p=argparse.ArgumentParser();p.add_argument('candidate');args=p.parse_args();q=Path(__file__).resolve().parent
records=[];missing=[]
for arch in ['arm64','x86_64']:
 for fmt,mode in [('au','full'),('vst3','full'),('au','switch'),('au','neural'),('au','stereo-edge')]+[('au',f'file-{i:02d}') for i in range(1,6)]:
  path=q/f'{args.candidate}-{fmt}-{arch}-{mode}.json'
  if not path.exists():missing.append(path.name);continue
  j=json.loads(path.read_text());m=re.search(r'SUMMARY checks=(\d+) failures=(\d+)','\n'.join(j['summary']))
  if not m:raise RuntimeError(f'Missing summary: {path}')
  records.append({'record':str(path),'format':fmt,'architecture':arch,'mode':mode,'checks':int(m[1]),'failures':int(m[2]),'exit_code':j['exit_code'],'unchanged_package_binary':j['unchanged_package_binary'],'package_manifest_sha256':j['package_manifest_sha256'],'plugin_sha256':j['plugin_sha256_before'],'harness_sha256':j['harness_sha256']})
result={'candidate':args.candidate,'primary_wrapper_checks':sum(x['checks'] for x in records),'primary_wrapper_failures':sum(x['failures'] for x in records),'complete':not missing,'missing':missing,'runs':records,'scope_limits':['Direct AU/VST3 API loading and rendering; no physical audio device or DAW routing certification.','Performance observations in these functional tests are contended.','Neural enabled control and runtime health do not prove model inference-result consumption.','Five locally installed factory vocals, first 20 seconds only; no independent note ground truth or listening panel. Do not redistribute source or output audio.','AU automation controls change at exact render boundaries; MIDI uses actual intra-callback offsets.','VST3 covers event bus, MIDI target audio, stereo and callback partitions; broad state/automation checks come from AU and parent processor tests.','Within-architecture buffer/offline identity is tested; cross-architecture sample identity is not required.','Transpose wet timing and long duration stress are separate qualification gates.']}
(q/f'{args.candidate}-wrapper-summary.json').write_text(json.dumps(result,indent=2)+'\n')
print(json.dumps({k:v for k,v in result.items() if k not in ['runs','scope_limits']},indent=2))
raise SystemExit(0 if result['complete'] and not result['primary_wrapper_failures'] and all(x['exit_code']==0 and x['unchanged_package_binary'] for x in records) else 2)
