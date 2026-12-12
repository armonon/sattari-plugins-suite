#!/usr/bin/env python3
"""Coordinate two paced AU hosts with an exact common release and measured overlap.
No run occurs until explicitly invoked. Default duration:7200audio/wall seconds.
"""
from pathlib import Path
import argparse,json,os,re,signal,subprocess,sys,time

def main():
 p=argparse.ArgumentParser(description=__doc__)
 p.add_argument('--bundle',type=Path,required=True)
 p.add_argument('--out',type=Path,required=True)
 p.add_argument('--seconds',type=float,default=7200)
 p.add_argument('--observe-only',action='store_true',help='Contended barrier smoke only; does not waive reported CPU failures')
 a=p.parse_args()
 if not 6<=a.seconds<=86400:p.error('seconds must be6..86400')
 out=a.out.resolve()
 if out.exists():p.error('--out must be new')
 out.mkdir(parents=True)
 q=Path(__file__).resolve().parent
 startfile=out/'shared-start.txt';children=[];record={'requested_seconds':a.seconds,'rate':48000,'block':512,'topology':'4profiles serial on one render thread + Transpose on a separate render thread;5instances in2processes','commands':[],'completed':False}
 try:
  for name,mode in [('four-profile','soak'),('transpose','transpose-soak')]:
   childout=out/name
   env=os.environ.copy();env['AUTOPITCH_READY_FILE']=str(out/(name+'.ready'));env['AUTOPITCH_START_FILE']=str(startfile)
   command=[sys.executable,str(q/'run_performance_v13.py'),'--bundle',str(a.bundle.resolve()),'--mode',mode,'--seconds',str(a.seconds),'--rate','48000','--block','512','--arch','arm64','--out',str(childout)]
   if a.observe_only:command.append('--observe-only')
   f=(out/(name+'-runner.log')).open('w')
   process=subprocess.Popen(command,stdout=f,stderr=subprocess.STDOUT,env=env,start_new_session=True)
   children.append((name,process,f));record['commands'].append(command)
  (out/'coordination.json').write_text(json.dumps(record,indent=2)+'\n')
  deadline=time.monotonic()+60
  while not all((out/(name+'.ready')).is_file() for name,_,_ in children):
   if any(process.poll() is not None for _,process,_ in children):raise RuntimeError('host exited before both became ready')
   if time.monotonic()>deadline:raise RuntimeError('host readiness deadline exceeded')
   time.sleep(.05)
  startAt=time.time()+2
  tmp=out/'shared-start.tmp';tmp.write_text(format(startAt,'.9f')+'\n');tmp.replace(startfile)
  record['requested_start_unix']=startAt;record['ready_records']={name:(out/(name+'.ready')).read_text().strip() for name,_,_ in children}
  (out/'coordination.json').write_text(json.dumps(record,indent=2)+'\n')
  print(json.dumps({'status':'running','seconds':a.seconds,'start_unix':startAt,'out':str(out)}),flush=True)
  heartbeat=time.monotonic()+60
  while any(process.poll() is None for _,process,_ in children):
   for name,process,_ in children:
    if process.poll() is not None and process.returncode!=0:
     logpath=out/name/'run.log'
     if not logpath.exists() or 'HOST_RUN_END ' not in logpath.read_text(errors='replace'):
      raise RuntimeError(f'{name} host failed before render completion: {process.returncode}')
   if time.monotonic()>=heartbeat:
    latest={}
    for name,_,_ in children:
     path=out/name/'run.log'
     lines=path.read_text(errors='replace').splitlines() if path.exists() else []
     latest[name]=[x for x in lines if x.startswith(('HEARTBEAT','TRANSPOSE_HEARTBEAT','PROCESS_RESOURCES'))][-2:]
    print(json.dumps({'status':'running','latest':latest}),flush=True);heartbeat+=60
   time.sleep(.25)
  spans={}
  for name,process,f in children:
   f.close()
   text=(out/name/'run.log').read_text(errors='replace')
   start=re.search(r'HOST_RUN_START .*?unix_seconds=([0-9.]+)',text)
   end=re.search(r'HOST_RUN_END .*?unix_seconds=([0-9.]+)',text)
   if start is None or end is None:raise RuntimeError('missing measured host start/end')
   spans[name]={'start_unix':float(start[1]),'end_unix':float(end[1]),'runner_exit_code':process.returncode}
  overlap=max(0,min(x['end_unix'] for x in spans.values())-max(x['start_unix'] for x in spans.values()))
  record.update(completed=True,measured_spans=spans,overlap_seconds=overlap,start_skew_seconds=max(x['start_unix'] for x in spans.values())-min(x['start_unix'] for x in spans.values()))
  record['scope']='Measured direct-host overlap; excludes prepare and post-run CSV export; not a physical audio-device or MainStage endurance run.'
  record['passed']=all(process.returncode==0 for _,process,_ in children) and overlap>=a.seconds-.1
  print(json.dumps(record,indent=2),flush=True)
 except BaseException as error:
  record['error']=str(error);record['passed']=False
  print('FAILED '+str(error),flush=True)
 finally:
  for _,process,f in children:
   if process.poll() is None:
    os.killpg(process.pid,signal.SIGTERM)
    try:process.wait(timeout=10)
    except subprocess.TimeoutExpired:os.killpg(process.pid,signal.SIGKILL);process.wait()
   f.close()
  (out/'coordination.json').write_text(json.dumps(record,indent=2)+'\n')
 return 0 if record.get('passed') else 1
if __name__=='__main__':raise SystemExit(main())
