#!/usr/bin/env python3
"""Exercise supervisor cleanup with temporary fake processes; never start audio."""
from pathlib import Path
import ast,hashlib,importlib.util,json,os,signal,sys,tempfile
HERE=Path(__file__).resolve().parent
source=HERE/'supervise_r9_endurance.py'
spec=importlib.util.spec_from_file_location('supervisor_under_test',source)
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
frozen={name:sha(HERE/name) for name in ['run_sustained_v13.py','run_performance_v13.py','au-performance-probe-v13']}
checks=[]
coordinator='''from pathlib import Path
import json,os,signal,subprocess,sys,time
out=Path(sys.argv[1]);mode=sys.argv[2];children=[];passed=False
try:
 for _ in range(2):children.append(subprocess.Popen([sys.executable,'-c','import time;time.sleep(30)'],start_new_session=True))
 (out/'workers.json').write_text(json.dumps([p.pid for p in children]))
 if mode=='normal' or mode in ('missing','malformed'):time.sleep(.12);passed=True
 else:
  while True:time.sleep(.02)
except BaseException:
 passed=False
finally:
 for p in children:
  if p.poll() is None:os.killpg(p.pid,signal.SIGTERM)
  p.wait(timeout=2)
 (out/'cleanup.json').write_text(json.dumps({'workers_reaped':True,'passed':passed}))
 if mode!='missing':
  (out/'run').mkdir(exist_ok=True)
  (out/'run/coordination.json').write_text(json.dumps([] if mode=='malformed' else {'completed':passed,'passed':passed}))
raise SystemExit(0 if passed else 1)
'''
awake='''#!/usr/bin/env python3
import os,sys,time
assert sys.argv[1:3]==['-i','-w']
pid=int(sys.argv[3])
while True:
 try:os.kill(pid,0)
 except ProcessLookupError:break
 time.sleep(.02)
'''
def alive(pid):
 try:os.kill(pid,0);return True
 except ProcessLookupError:return False

def run(name,mode,trigger,expected):
 with tempfile.TemporaryDirectory(prefix='autopitch-supervisor-mock-') as directory:
  out=Path(directory);script=out/'fake_coordinator.py';script.write_text(coordinator)
  wake=out/'fake_caffeinate';wake.write_text(awake);wake.chmod(0o700)
  record={'before':{'fake_identity':'unchanged'},'completed':False}
  m.identities=lambda plan:{'fake_identity':'unchanged'}
  triggered=False
  def snapshot(stage):
   nonlocal triggered
   if trigger=='before' and stage=='before-launch':raise RuntimeError('injected before-launch failure')
   if trigger=='after' and stage=='after-exit':raise RuntimeError('injected after-exit failure')
   if triggered or stage!='during-run' or not (out/'workers.json').exists():return
   triggered=True
   if trigger=='keyboard':raise KeyboardInterrupt()
   if trigger=='sigint':os.kill(os.getpid(),signal.SIGINT)
   if trigger=='sigterm':os.kill(os.getpid(),signal.SIGTERM)
   if trigger=='snapshot':raise RuntimeError('injected monitoring failure')
  command=[sys.executable,str(script),str(out),mode]
  assert Path(command[1]).is_relative_to(out),'Only a temporary fake coordinator may run'
  with (out/'runner.log').open('w') as log:
   handlers=m.monitor(command,record,out,log,snapshot,caffeinate=str(wake if trigger!='awake-launch' else out/'absent'),sample_seconds=.05)
  try:
   code=m.finalize(record,{},out)
  finally:
   for sig,handler in handlers.items():signal.signal(sig,handler)
  saved=json.loads((out/'supervision.json').read_text());assert code==expected,(name,code,saved)
  assert saved['completed'] and saved['passed']==(expected==0)
  workers=json.loads((out/'workers.json').read_text()) if (out/'workers.json').exists() else []
  for pid in workers+[saved[k] for k in ['coordinator_pid','caffeinate_pid'] if k in saved]:assert not alive(pid),(name,pid)
  if workers:assert json.loads((out/'cleanup.json').read_text())['workers_reaped']
  if expected in (130,143):assert saved['status']=='interrupted' and saved['cleanup_requested']=='SIGINT to direct coordinator'
  if mode in ('missing','malformed'):assert 'coordination_error' in saved and saved['passed'] is False
  checks.append({'case':name,'exit_code':code,'status':saved['status'],'all_fake_processes_reaped':True,'final_record_written':True,'passed':True})

for case in [
 ('normal-completion','normal',None,0),
 ('missing-coordination','missing',None,1),
 ('malformed-coordination','malformed',None,1),
 ('keyboard-interruption','wait','keyboard',130),
 ('actual-sigint','wait','sigint',130),
 ('actual-sigterm','wait','sigterm',143),
 ('monitoring-error','wait','snapshot',1),
 ('prelaunch-error','wait','before',1),
 ('caffeinate-launch-error','wait','awake-launch',1),
 ('final-snapshot-error','normal','after',1)]:run(*case)
# Structural control: production cleanup remains at least35s; no timing runner edit.
tree=ast.parse(source.read_text())
assert any(isinstance(n,ast.Call) and isinstance(n.func,ast.Attribute) and n.func.attr=='wait' and any(k.arg=='timeout' and isinstance(k.value,ast.Constant) and k.value.value==35 for k in n.keywords) for n in ast.walk(tree))
assert frozen=={name:sha(HERE/name) for name in frozen}
result={'scope':'Temporary fake coordinator/caffeinate/two sleeping worker groups only. No actual endurance, Neural Pitch, plugin/DSP, system caffeinate, production source or frozen timing runner execution/mutation.','supervisor_sha256':sha(source),'passed':len(checks),'total':len(checks),'checks':checks,'frozen_runner_harness_hashes_unchanged':frozen,'graceful_wait_seconds':35}
(HERE/'r9-endurance-supervisor-controls.json').write_text(json.dumps(result,indent=2)+'\n')
print(json.dumps({'passed':len(checks),'total':len(checks),'supervisor_sha256':result['supervisor_sha256']},indent=2))
