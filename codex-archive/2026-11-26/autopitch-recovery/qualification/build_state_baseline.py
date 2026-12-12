from pathlib import Path
import subprocess, shlex
root=Path('/Users/lillypad/Documents/Codex/2026-11-26/i-w')
build=root/'work/autopitch-review/forensic-build'
out=root/'work/autopitch-recovery/qualification'
commands=subprocess.run(['ninja','-t','commands','AutoPitchReviewProbe'],cwd=build,capture_output=True,text=True,check=True).stdout.splitlines()
compile=shlex.split(next(c for c in commands if c.startswith('/usr/bin/c++') and 'live_midi_processor_probe.cpp' in c))
old_obj=compile[compile.index('-o')+1]
new_obj=str(out/'state-baseline.o')
for flag,suffix in [('-MT',''),('-MF','.d'),('-o','')]:compile[compile.index(flag)+1]=new_obj+suffix
compile[compile.index('-c')+1]=str(root/'work/autopitch-recovery/source/plugins/auto-pitch/tests/recovery_state_contract.cpp')
link=shlex.split(next(c for c in commands if ' -o AutoPitchReviewProbe ' in c))
assert link[:2]==[':','&&'] and link[-2:]==['&&',':']
link=link[2:-2]
link[link.index(old_obj)]=new_obj
link[link.index('-o')+1]=str(out/'state-baseline')
with (out/'state-baseline-build.log').open('w') as log:
 subprocess.run(compile,cwd=build,stdout=log,stderr=subprocess.STDOUT,check=True)
 subprocess.run(link,cwd=build,stdout=log,stderr=subprocess.STDOUT,check=True)
with (out/'state-baseline.log').open('w') as log:
 result=subprocess.run([str(out/'state-baseline')],stdout=log,stderr=subprocess.STDOUT)
print('Baseline contract exit',result.returncode)
