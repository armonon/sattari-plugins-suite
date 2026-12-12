#!/usr/bin/env python3
"""Prepare only until parent supplies completed final build identities. No shared edits."""
from pathlib import Path
import argparse,datetime,hashlib,json,shlex,shutil,subprocess
HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[3]
BUILD=ROOT/'work/autopitch-recovery/build'
SOURCE=ROOT/'work/autopitch-recovery/source'
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def native(command):
 result=[];i=0
 while i<len(command):
  if command[i]=='-arch':
   if command[i+1]=='arm64':result+=command[i:i+2]
   i+=2
  else:result.append(command[i]);i+=1
 return result

def main():
 p=argparse.ArgumentParser(description=__doc__)
 p.add_argument('--expected-commit',required=True)
 p.add_argument('--expected-shared-sha256',required=True)
 p.add_argument('--expected-rubberband-sha256',required=True)
 p.add_argument('--expected-main-evaluator-sha256',required=True)
 p.add_argument('--final-build-ready',action='store_true')
 args=p.parse_args()
 pins=json.loads((HERE/'identity-pins.json').read_text())
 for key,value in pins.items():
  if key.endswith('sha256'):assert isinstance(value,str) and len(value)==64 and all(c in '0123456789abcdef' for c in value),'Final R9 pin missing: '+key
 assert isinstance(pins['source_commit'],str) and len(pins['source_commit'])==40,'Final R9 source commit missing'
 assert (args.expected_commit,args.expected_shared_sha256,args.expected_rubberband_sha256,args.expected_main_evaluator_sha256)==(pins['source_commit'],pins['shared_code_sha256'],pins['rubberband_sha256'],pins['main_evaluator_sha256'])
 if not args.final_build_ready:p.error('Final completed-build confirmation required; preparation is not permission to compile/link')
 commit=subprocess.check_output(['git','rev-parse','HEAD'],cwd=SOURCE,text=True).strip()
 assert commit==args.expected_commit
 assert not subprocess.check_output(['git','status','--porcelain'],cwd=SOURCE,text=True).strip(),'Source must be clean'
 shared=BUILD/'SattariAutoPitch_artefacts/Release/libSattari Auto Pitch_SharedCode.a'
 rb=BUILD/'libsattari_rubberband.a';reference=BUILD/'AutoPitchVocalEvaluation'
 assert sha(shared)==args.expected_shared_sha256 and sha(rb)==args.expected_rubberband_sha256
 assert sha(reference)==args.expected_main_evaluator_sha256
 frozen=HERE/'frozen'
 if frozen.exists():raise RuntimeError('Refusing to overwrite frozen link inputs')
 frozen.mkdir();shutil.copy2(reference,frozen/'reference-AutoPitchVocalEvaluation')
 ninja=shutil.which('ninja');assert ninja
 lines=subprocess.check_output([ninja,'-C',str(BUILD),'-t','commands','AutoPitchVocalEvaluation'],text=True).splitlines()
 compile_lines=[shlex.split(line) for line in lines if '/auto_pitch_vocal_evaluation.cpp' in line and ' -c ' in line]
 link_lines=[shlex.split(line) for line in lines if ' -o AutoPitchVocalEvaluation ' in line]
 assert len(compile_lines)==len(link_lines)==1,(len(compile_lines),len(link_lines))
 compile_command=native(compile_lines[0]);link_command=native(link_lines[0])
 if link_command[:2]==[':','&&']:link_command=link_command[2:]
 if link_command[-2:]==['&&',':']:link_command=link_command[:-2]
 assert not any(t in ['&&','||',';'] for t in link_command)
 main_object=compile_command[compile_command.index('-o')+1]
 source=HERE/'realtime_neural_vocal_evaluation.cpp';obj=frozen/'evaluation.o';binary=frozen/'evaluation'
 for flag,replacement in [('-o',str(obj)),('-MT',str(obj)),('-MF',str(frozen/'evaluation.d'))]:
  if flag in compile_command:compile_command[compile_command.index(flag)+1]=replacement
 compile_command[-1]=str(source)
 inputs={}
 for i,token in enumerate(link_command):
  if token==main_object:link_command[i]=str(obj);continue
  if token.endswith(('.a','.o','.dylib')):
   original=Path(token);original=original if original.is_absolute() else BUILD/original
   assert original.is_file(),original
   resolved=original.resolve();dest=frozen/resolved.name
   if dest.exists():assert sha(dest)==sha(original)
   else:shutil.copy2(original,dest)
   link_command[i]=str(dest)
   inputs[str(original)]={'frozen':str(dest),'sha256':sha(dest)}
  elif token.startswith('-Wl,-rpath,'):
   link_command[i]='-Wl,-rpath,'+str(frozen)
 link_command[link_command.index('-o')+1]=str(binary)
 assert str(obj) in link_command
 runtime=[item for item in inputs.values() if 'libonnxruntime' in Path(item['frozen']).name]
 assert len(runtime)==1 and runtime[0]['sha256']==pins['runtime_sha256'],'Final runtime identity mismatch'
 record={'source_commit':commit,'identity_pins_sha256':sha(HERE/'identity-pins.json'),'created_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'architecture':'arm64 native','scope':'Actual finalR9 linked processor; harness-only source, no production mutations. Final hashes supplied after parent build-ready.','plan_sha256':sha(HERE/'plan.json'),'harness_sha256':sha(source),'processor_header_sha256':sha(SOURCE/'plugins/auto-pitch/src/PluginProcessor.h'),'live_header_sha256':sha(SOURCE/'core/include/sattari_audio_core/SattariLivePitchEngine.h'),'reference_main_evaluator_sha256':sha(frozen/'reference-AutoPitchVocalEvaluation'),'compile':compile_command,'link':link_command,'frozen_inputs':inputs}
 (HERE/'build-provenance.json').write_text(json.dumps(record,indent=2)+'\n')
 for label,cmd in [('compile',compile_command),('link',link_command)]:
  with (HERE/(label+'.log')).open('w') as f:subprocess.run(cmd,cwd=BUILD,stdout=f,stderr=subprocess.STDOUT,check=True)
 record['binary_sha256']=sha(binary);record['status']='linked-not-run'
 record['loaded_dependencies']=subprocess.check_output(['/usr/bin/otool','-L',str(binary)],text=True)
 (HERE/'build-provenance.json').write_text(json.dumps(record,indent=2)+'\n')
 print(json.dumps({'binary':str(binary),'sha256':record['binary_sha256'],'source_commit':commit}))
if __name__=='__main__':main()
