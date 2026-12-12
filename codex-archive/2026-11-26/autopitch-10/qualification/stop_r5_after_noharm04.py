from pathlib import Path
import datetime,json,os,signal,subprocess,time
q=Path(__file__).resolve().parent;out=q/'r5-noharm-arm64';parent=39848
while True:
 try:records=json.loads((out/'results.json').read_text())
 except (FileNotFoundError,json.JSONDecodeError):records=[]
 if any(x['name']=='noharm-04' for x in records):break
 try:os.kill(parent,0)
 except ProcessLookupError:raise SystemExit('runner exited before boundary')
 time.sleep(.1)
# Freeze the dispatcher before inspecting its directly owned subprocesses.
# A next check may have just launched; preserve its partial log and mark it
# interrupted rather than counting it or letting a stale-candidate matrix run.
os.kill(parent,signal.SIGSTOP)
result=subprocess.run(['pgrep','-P',str(parent)],capture_output=True,text=True)
children=[int(x) for x in result.stdout.split()]
terminated=[]
for pid in children:
 try:
  command=subprocess.check_output(['ps','-p',str(pid),'-o','command='],text=True).strip()
  os.kill(pid,signal.SIGTERM);terminated.append({'pid':pid,'command':command})
 except (ProcessLookupError,subprocess.CalledProcessError):pass
os.kill(parent,signal.SIGTERM)
try:os.kill(parent,signal.SIGCONT)
except ProcessLookupError:pass
record={'status':'interrupted-for-new-candidate','candidate':'R5','reason':'R6 Live octave reacquisition and UI repairs supersede R5; parent directed retaining completed evidence and stopping remaining old-candidate qualification.','stopped_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'completed_checks':[x['name'] for x in records],'completed_result_codes':{x['name']:x['exit_code'] for x in records},'terminated_after_boundary':terminated,'remaining_checks_not_qualified':['noharm-05','noharm-06','noharm-07','noharm-09','noharm-10','noharm-11','noharm-12'],'rosetta_noharm_started':False,'wrappers_started':False}
(out/'interruption.json').write_text(json.dumps(record,indent=2)+'\n');print(json.dumps(record,indent=2),flush=True)
