#!/usr/bin/env python3
"""Compile diagnostic copies only; Ninja is queried read-only for exact original commands."""
import argparse,datetime,hashlib,json,os,pathlib,shlex,subprocess,time
p=argparse.ArgumentParser();p.add_argument('kind',choices=['studio-allocation','transpose-reset']);a=p.parse_args()
root=pathlib.Path.cwd();src=root/'work/autopitch-recovery/source';build=root/'work/autopitch-recovery/build';q=root/'work/autopitch-10/qualification';out=q/('r6-diagnostic-'+a.kind);out.mkdir()
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
if a.kind=='studio-allocation':
 target='AutoPitchStudioReacquisitionContract';name='studio_reacquisition_contract.cpp';original=src/'plugins/auto-pitch/tests'/name;s=original.read_text()
 s=s.replace('bool finite = true;','bool finite = true; bool printedAllocation = false;')
 s=s.replace('allocations += resetCounts.allocations;', '''allocations += resetCounts.allocations;
            if (resetCounts.allocations && ! printedAllocation) {
                printedAllocation = true;
                std::printf ("ALLOCATION_DIAGNOSTIC rate=%.0f case=%s variable=%d sample=%d phase=reset\\n", rate, test.name, varyingBlocks, done);
                sattari_allocation_audit_print ("RESET", &resetCounts); sattari_allocation_audit_print_traces();
            }''')
 s=s.replace('allocations += counts.allocations;', '''allocations += counts.allocations;
        if (counts.allocations && ! printedAllocation) {
            printedAllocation = true;
            std::printf ("ALLOCATION_DIAGNOSTIC rate=%.0f case=%s variable=%d sample=%d callback=%d phase=process\\n", rate, test.name, varyingBlocks, done, n);
            sattari_allocation_audit_print ("CALLBACK", &counts); sattari_allocation_audit_print_traces();
        }''')
else:
 target='AutoPitchTransposeAnalysisContract';name='transpose_analysis_contract.cpp';original=src/'plugins/auto-pitch/tests'/name
 s='#define main originalContractMain\n#include "'+str(original)+'"\n#undef main\n'+r'''
void compareDiagnostic(const char* label,double rate,const Render& a,const Render& b) {
 double max=0,energy=0;size_t at=0,nonzero=0;for(size_t i=0;i<a.samples.size();++i){double d=std::abs(double(a.samples[i])-b.samples[i]);energy+=d*d;if(d>max){max=d;at=i;}nonzero+=d!=0;}
 std::printf("DIAGNOSTIC rate=%.0f case=%s max=%.17g rms=%.17g frame=%zu channel=%zu nonzero=%zu finite=%d/%d a=%.17g b=%.17g\n",rate,label,max,std::sqrt(energy/a.samples.size()),at/2,at%2,nonzero,a.finite,b.finite,double(a.samples[at]),double(b.samples[at]));
}
int main(){juce::ScopedJuceInitialiser_GUI init;
 for(double rate:{44100.,48000.,96000.}){
  Processor p;Head h;configure(p,h,rate);set(p,"xposeSemis",-7);resetAtStart(p,h);
  auto first=seconds(p,h,.4,233.3,{64});resetAtStart(p,h);auto repeat=seconds(p,h,.4,233.3,{64});
  compareDiagnostic("same-ratio-repeat-reset-fixed",rate,first,repeat);
  resetAtStart(p,h);auto fragmented=seconds(p,h,.4,233.3,{1,63,127,17,512,95,256});
  compareDiagnostic("same-ratio-reset-fragmented",rate,repeat,fragmented);
  set(p,"xposeSemis",12);resetAtStart(p,h);seconds(p,h,.3,220.7);
  set(p,"xposeSemis",-7);resetAtStart(p,h);auto changed=seconds(p,h,.4,233.3,{64});
  resetAtStart(p,h);auto changedRepeat=seconds(p,h,.4,233.3,{64});
  compareDiagnostic("changed-ratio-reset-vs-repeat-fixed",rate,changed,changedRepeat);
  Processor fresh;Head hf;configure(fresh,hf,rate);set(fresh,"xposeSemis",-7);resetAtStart(fresh,hf);auto freshFragments=seconds(fresh,hf,.4,233.3,{1,63,127,17,512,95,256});
  compareDiagnostic("fresh-instance-partition",rate,first,freshFragments);
  finish(p);finish(fresh);
 }
}
'''
cpp=out/name;cpp.write_text(s);obj=out/'diagnostic.o';exe=out/'diagnostic';oldobj='CMakeFiles/'+target+'.dir/tests/'+name+'.o'
commands=subprocess.check_output(['ninja','-t','commands',target],cwd=build,text=True).splitlines()
compile_old=next(c for c in commands if ' -c '+str(original) in c)
link_old=commands[-1];cc=shlex.split(compile_old);ld=shlex.split(link_old)
if ld[:2]==[':', '&&']:ld=ld[2:]
if ld[-2:]==['&&', ':']:ld=ld[:-2]
assert '&&' not in cc and '&&' not in ld
# Preserve original optimization/definitions, but compile native only for diagnosis.
def native(command):
 result=[];i=0
 while i<len(command):
  if command[i]=='-arch' and command[i+1]=='x86_64':i+=2;continue
  result.append(command[i]);i+=1
 return result
cc=native(cc);ld=native(ld)
for flag,replacement in [('-o',str(obj)),('-MT',str(obj)),('-MF',str(out/'diagnostic.d'))]:
 if flag in cc:cc[cc.index(flag)+1]=replacement
cc[cc.index(str(original))]=str(cpp);cc+=['-I'+str(original.parent)]
ld=[str(obj) if x==oldobj else x for x in ld];ld[ld.index('-o')+1]=str(exe)
inputs={}
for token in ld:
 f=pathlib.Path(token);f=f if f.is_absolute() else build/f
 if f.is_file() and (str(f).endswith(('.a','.dylib','.o'))):inputs[str(f)]=sha(f)
record={'scope':'Diagnostic copy only. Unchanged production source and frozen R6 libraries; no gate change or replacement of release executable.','started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'original_source':str(original),'original_source_sha256':sha(original),'diagnostic_source_sha256':sha(cpp),'compile_command':cc,'link_command':ld,'link_inputs_sha256':inputs}
(out/'manifest.json').write_text(json.dumps(record,indent=2)+'\n');env={k:v for k,v in os.environ.items() if not k.startswith('DYLD_') and k!='LD_LIBRARY_PATH'};env['SATTARI_SESSION_ID']='r6-diagnostic-'+a.kind
for label,command in [('compile',cc),('link',ld)]:
 with (out/(label+'.log')).open('w') as log:r=subprocess.run(command,cwd=build,stdout=log,stderr=subprocess.STDOUT,env=env)
 record[label+'_exit']=r.returncode;(out/'manifest.json').write_text(json.dumps(record,indent=2)+'\n')
 if r.returncode:print(label+' failed: '+str(out));raise SystemExit(r.returncode)
record['binary_sha256']=sha(exe)
with (out/'run.log').open('w') as log:r=subprocess.run(['/usr/bin/arch','-arm64',str(exe)],stdout=log,stderr=subprocess.STDOUT,env=env,timeout=600)
record['run_exit']=r.returncode;record['link_inputs_unchanged']=all(sha(pathlib.Path(f))==h for f,h in inputs.items());record['binary_sha256_after']=sha(exe)
(out/'manifest.json').write_text(json.dumps(record,indent=2)+'\n');print(json.dumps({'out':str(out),'run_exit':r.returncode,'link_inputs_unchanged':record['link_inputs_unchanged']},indent=2))
