from pathlib import Path
import subprocess,json,hashlib,sys
here=Path(__file__).resolve().parent
src=here.parents[1]/'autopitch-recovery'/'source'
onnx=src/'third_party'/'onnxruntime-1.22.0'
commands={
 'plain':['clang++','-O2','-std=c++17','-pthread','-DSATTARI_HAS_ONNX=0','-I'+str(src/'core/include'),str(here/'neural_handoff_contract.cpp'),'-o',str(here/'neural-handoff-contract')],
 'onnx':['clang++','-O2','-std=c++17','-pthread','-DSATTARI_HAS_ONNX=1','-I'+str(src/'core/include'),'-isystem',str(onnx/'include'),str(here/'neural_handoff_contract.cpp'),str(onnx/'lib/libonnxruntime.1.22.0.dylib'),'-Wl,-rpath,'+str(onnx/'lib'),'-o',str(here/'neural-handoff-onnx-contract')],
 'tsan':['clang++','-O1','-g','-std=c++17','-pthread','-fsanitize=thread','-DSATTARI_HAS_ONNX=0','-I'+str(src/'core/include'),str(here/'neural_handoff_contract.cpp'),'-o',str(here/'neural-handoff-tsan-contract')]
}
commands['onnx-tsan']=commands['onnx'].copy()
commands['onnx-tsan'][1:1]=['-g','-fsanitize=thread']
commands['onnx-tsan'][-1]=str(here/'neural-handoff-onnx-tsan-contract')
mode=sys.argv[1] if len(sys.argv)>1 else 'plain'
command=commands[mode]
subprocess.run(command,check=True)
run=[command[-1]]
if mode.startswith('onnx'):run += [str(src/'plugins/auto-pitch/models/crepe.onnx')]
log=here/('neural-'+mode+'.log')
with log.open('w') as f:r=subprocess.run(run,stdout=f,stderr=subprocess.STDOUT)
record={'command':command,'run':run,'returncode':r.returncode,'test_source_sha256':hashlib.sha256((here/'neural_handoff_contract.cpp').read_bytes()).hexdigest(),'tracker_source_sha256':hashlib.sha256((src/'core/include/sattari_audio_core/SattariCrepePitch.h').read_bytes()).hexdigest(),'binary_sha256':hashlib.sha256(Path(command[-1]).read_bytes()).hexdigest()}
(here/('neural-'+mode+'.json')).write_text(json.dumps(record,indent=2)+'\n')
print(log.read_text());sys.exit(r.returncode)
