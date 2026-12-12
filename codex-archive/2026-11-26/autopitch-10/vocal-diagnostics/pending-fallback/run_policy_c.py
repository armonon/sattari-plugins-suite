from pathlib import Path
import subprocess,json,hashlib,time,datetime
b=Path(__file__).resolve().parent;d=b/'supported_fold';sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest();plan=json.loads((b/'policy-c-plan.json').read_text());assert sha(d/'sattari_audio_core/SattariLivePitchEngine.h')==plan['header_sha256'];record={'started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'plan_sha256':sha(b/'policy-c-plan.json'),'scope':'Functional contended scratch checks, not callback performance. No source or gate changes after registration.','runs':[]}
for name,source in [('actual','actual_engine_diagnostic.cpp'),('development','development_contract.cpp'),('generalization','generalization.cpp'),('continuous','continuous_diagnostic.cpp')]:
 binary=d/name;cmd=['/usr/bin/clang++','-std=c++17','-O3','-arch','arm64','-arch','x86_64','-I'+str(d),str(b/source),'-o',str(binary)]
 with (d/(name+'-build.log')).open('w') as f:subprocess.run(cmd,stdout=f,stderr=subprocess.STDOUT,check=True)
 for arch in ['arm64','x86_64']:
  args=['/usr/bin/arch','-'+arch,str(binary)]
  if name=='actual':args.append(str(d/('actual'+('' if arch=='arm64' else '-x86_64')+'.csv')))
  start=time.monotonic()
  with (d/(name+'-'+arch+'.log')).open('w') as f:r=subprocess.run(args,stdout=f,stderr=subprocess.STDOUT)
  item={'test':name,'architecture':arch,'exit_code':r.returncode,'elapsed_seconds_functional_contended':time.monotonic()-start,'binary_sha256':sha(binary),'source_sha256':sha(b/source),'compile_command':cmd};record['runs'].append(item);(d/'run-record.json').write_text(json.dumps(record,indent=2)+'\n');print(json.dumps(item),flush=True)
record['completed_utc']=datetime.datetime.now(datetime.timezone.utc).isoformat();(d/'run-record.json').write_text(json.dumps(record,indent=2)+'\n')
