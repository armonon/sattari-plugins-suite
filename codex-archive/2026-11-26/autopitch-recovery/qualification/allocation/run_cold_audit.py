#!/usr/bin/env python3
import hashlib,json,pathlib,platform,subprocess,time,sys
base=pathlib.Path(__file__).resolve().parents[2]
build=base/'build'
exe=pathlib.Path(__file__).parent/'AutoPitchColdStartAudit'
files=[exe,build/'libSattariAllocationAudit.dylib',build/'SattariAutoPitch_artefacts/Release/libSattari Auto Pitch_SharedCode.a',build/'libsattari_rubberband.a',base/'source/third_party/onnxruntime-1.22.0/lib/libonnxruntime.dylib']
def snapshot():
    return {str(p):{'sha256':hashlib.sha256(p.read_bytes()).hexdigest(),'bytes':p.stat().st_size,'mtime_ns':p.stat().st_mtime_ns} for p in files}
arch=sys.argv[1]
label=sys.argv[2] if len(sys.argv)>2 else arch
out=pathlib.Path(__file__).parent
report={'architecture':arch,'host':platform.platform(),'command':['/usr/bin/arch','-'+arch,str(exe)]+sys.argv[3:],'before':snapshot(),'start_unix':time.time()}
(out/(label+'-start.json')).write_text(json.dumps(report,indent=2))
with (out/(label+'.log')).open('w') as log:
    result=subprocess.run(report['command'],stdout=log,stderr=subprocess.STDOUT,timeout=300)
report.update(exit_code=result.returncode,elapsed_seconds=time.time()-report['start_unix'],after=snapshot())
report['artifacts_unchanged']=report['before']==report['after']
(out/(label+'.json')).write_text(json.dumps(report,indent=2))
print(json.dumps({'label':label,'exit_code':result.returncode,'elapsed_seconds':report['elapsed_seconds'],'artifacts_unchanged':report['artifacts_unchanged']}))
sys.exit(0 if report['artifacts_unchanged'] and result.returncode==0 else 1)
