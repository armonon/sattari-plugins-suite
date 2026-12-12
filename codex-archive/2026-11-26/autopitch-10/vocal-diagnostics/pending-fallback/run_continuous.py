from pathlib import Path
import subprocess,json,time,hashlib
b=Path(__file__).resolve().parent;record=[]
for policy in ['baseline','hold_prior','supported_first']:
 d=b/policy;binary=d/'continuous';source=b/'continuous_diagnostic.cpp'
 cmd=['/usr/bin/clang++','-std=c++17','-O3','-arch','arm64','-arch','x86_64','-I'+str(d),str(source),'-o',str(binary)]
 with (d/'continuous-build.log').open('w') as f:subprocess.run(cmd,stdout=f,stderr=subprocess.STDOUT,check=True)
 start=time.monotonic()
 with (d/'continuous-arm64.log').open('w') as f:r=subprocess.run(['/usr/bin/arch','-arm64',str(binary)],stdout=f,stderr=subprocess.STDOUT)
 item={'policy':policy,'architecture':'arm64','exit_code':r.returncode,'elapsed_seconds_functional_contended':time.monotonic()-start,'binary_sha256':hashlib.sha256(binary.read_bytes()).hexdigest(),'compile_command':cmd};record.append(item);(b/'continuous-run-record.json').write_text(json.dumps(record,indent=2)+'\n');print(json.dumps(item),flush=True)
