from pathlib import Path
import subprocess,sys,hashlib,json,datetime,time
b=Path(__file__).resolve().parent
if len(sys.argv)!=3 or sys.argv[1] not in ['hold_prior','supported_first'] or sys.argv[2]!='--execute-after-cpu-window':
 raise SystemExit('Usage: run_policies.py {hold_prior|supported_first} --execute-after-cpu-window')
policy=sys.argv[1];out=b/policy
plan=json.loads((b/'plan.json').read_text());sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
assert sha(out/'sattari_audio_core/SattariLivePitchEngine.h')==plan['policies'][policy]['header_sha256']
record={'policy':policy,'started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'scope':'Functional scratch comparison, not callback performance. Frozen plan and unchanged synthetic gates.','header_sha256':plan['policies'][policy]['header_sha256'],'runs':[]}
for name,source in [('actual','actual_engine_diagnostic.cpp'),('development','development_contract.cpp'),('generalization','generalization.cpp')]:
 binary=out/name
 command=['/usr/bin/clang++','-std=c++17','-O3','-arch','arm64','-arch','x86_64','-I'+str(out),str(b/source),'-o',str(binary)]
 with (out/(name+'-build.log')).open('w') as f:subprocess.run(command,stdout=f,stderr=subprocess.STDOUT,check=True)
 args=['/usr/bin/arch','-arm64',str(binary)]
 if name=='actual':args.append(str(out/'actual.csv'))
 start=time.monotonic()
 with (out/(name+'-arm64.log')).open('w') as f:run=subprocess.run(args,stdout=f,stderr=subprocess.STDOUT)
 item={'name':name,'architecture':'arm64','exit_code':run.returncode,'elapsed_seconds_functional_contended':time.monotonic()-start,'binary_sha256':sha(binary),'source_sha256':sha(b/source),'compile_command':command}
 record['runs'].append(item);(out/'run-record.json').write_text(json.dumps(record,indent=2)+'\n');print(json.dumps(item),flush=True)
record['completed_utc']=datetime.datetime.now(datetime.timezone.utc).isoformat();(out/'run-record.json').write_text(json.dumps(record,indent=2)+'\n')
