from pathlib import Path
import subprocess,json,hashlib,os
q=Path(__file__).resolve().parent;s=q.parents[1]/'autopitch-recovery/source';onnx=s/'third_party/onnxruntime-1.22.0'
records=[]
for version in ['before','after']:
 exe=q/('neural-race-'+version)
 cmd=['clang++','-O1','-g','-std=c++17','-pthread','-fsanitize=thread','-DSATTARI_HAS_ONNX=1']
 if version=='before':cmd+=['-I'+str(q/'baseline-include')]
 cmd+=['-I'+str(s/'core/include'),'-isystem',str(onnx/'include'),str(q/'neural_race_regression.cpp'),str(onnx/'lib/libonnxruntime.1.22.0.dylib'),'-Wl,-rpath,'+str(onnx/'lib'),'-o',str(exe)]
 subprocess.run(cmd,check=True)
 log=q/('neural-race-'+version+'.log')
 env=os.environ.copy();env['TSAN_OPTIONS']='halt_on_error=0:exitcode=66'
 with log.open('w') as f:r=subprocess.run([str(exe),str(s/'plugins/auto-pitch/models/crepe.onnx')],stdout=f,stderr=subprocess.STDOUT,env=env,timeout=120)
 text=log.read_text();reports=text.count('WARNING: ThreadSanitizer: data race')
 records.append({'version':version,'compile_command':cmd,'returncode':r.returncode,'race_reports':reports,'log_sha256':hashlib.sha256(log.read_bytes()).hexdigest()})
 print(version,'returncode',r.returncode,'race_reports',reports)
(q/'neural-race-regression.json').write_text(json.dumps(records,indent=2)+'\n')
assert records[0]['race_reports']>0 and records[0]['returncode']!=0
assert records[1]['race_reports']==0 and records[1]['returncode']==0
