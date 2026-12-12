#!/usr/bin/env python3
"""Versioned direct-AU timing runner. Every output directory must be new."""
from pathlib import Path
import argparse,csv,datetime,hashlib,json,os,subprocess,time

def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def main():
 p=argparse.ArgumentParser(description=__doc__)
 p.add_argument('--bundle',type=Path,required=True)
 p.add_argument('--mode',choices=['soak','accelerated','profile-soak','profile-accelerated','transpose-soak','transpose-accelerated','transpose-fixed-soak','transpose-fixed-accelerated'],required=True)
 p.add_argument('--seconds',type=float,default=30)
 p.add_argument('--profile',type=int,choices=range(4))
 p.add_argument('--rate',type=int,choices=[44100,48000,96000],default=48000)
 p.add_argument('--block',type=int,choices=[64,128,256,512,1024],default=512)
 p.add_argument('--arch',choices=['arm64','x86_64'],default='arm64')
 p.add_argument('--qos',choices=['default','user-interactive'],default='default')
 p.add_argument('--observe-only',action='store_true',help='Report CPU failures without making them the harness exit status (e.g. contended harness smoke)')
 p.add_argument('--out',type=Path,required=True)
 a=p.parse_args()
 if a.seconds<6 or a.seconds>86400:p.error('--seconds must be6..86400 so settled measurements have enough audio')
 if a.mode.startswith('profile-')!=(a.profile is not None):p.error('--profile is required only with profile-soak/profile-accelerated')
 q=Path(__file__).resolve().parent;h=q/'au-performance-probe-v10';source=q/'au-performance-probe-v10.mm'
 bundle=a.bundle.resolve();exe=bundle/'Contents/MacOS/Sattari Auto Pitch'
 if not exe.is_file():p.error('requested AU executable is absent')
 out=a.out.resolve()
 if out.exists():p.error('--out must be a new directory')
 out.mkdir(parents=True)
 command=['/usr/bin/arch','-'+a.arch,str(h),str(bundle),a.mode,str(a.seconds)]
 if a.profile is not None:command.append(str(a.profile))
 command.append(str(a.rate))
 env={k:v for k,v in os.environ.items() if not k.startswith('DYLD_') and k!='LD_LIBRARY_PATH'}
 env.update(AUTOPITCH_REQUIRE_BUNDLED_ONNX='1',AUTOPITCH_HOST_QOS=a.qos,AUTOPITCH_HOST_BLOCK_SIZE=str(a.block),AUTOPITCH_TIMING_CSV=str(out/'callbacks.csv'),AUTOPITCH_ENFORCE_CPU_BUDGET='0' if a.observe_only else '1',SATTARI_SESSION_ID='autopitch-v10-'+out.name)
 record={'started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'command':command,'plugin_sha256_before':sha(exe),'harness_sha256':sha(h),'harness_source_sha256':sha(source),'rate':a.rate,'block':a.block,'requested_seconds':a.seconds,'profile':a.profile,'mode':a.mode,'arch':a.arch,'qos_request':a.qos,'cpu_gate_enforced':not a.observe_only,'quiet_run_status':'not established by this runner; coordinate other workloads','scope':'Direct AU host API, includes first and partial callbacks; maximum frames per slice configured2048. CPU is caller thread only. Host analysis/automation/pacing/deviceIO excluded; no DAW or audio-device claim.'}
 (out/'result.json').write_text(json.dumps(record,indent=2)+'\n')
 start=time.monotonic()
 with (out/'run.log').open('w') as f:
  try:r=subprocess.run(command,stdout=f,stderr=subprocess.STDOUT,env=env,timeout=max(120,a.seconds*4+120));record['exit_code']=r.returncode
  except subprocess.TimeoutExpired:record['exit_code']=None;record['timed_out']=True
 record['elapsed_seconds']=time.monotonic()-start;record['plugin_sha256_after']=sha(exe);record['plugin_unchanged']=record['plugin_sha256_before']==record['plugin_sha256_after']
 lines=(out/'run.log').read_text(errors='replace').splitlines()
 record['summary']=[line for line in lines if line.startswith(('SUMMARY','FAIL','ERROR','CPU_QUALIFICATION','CALLBACK_TIMING','SOAK_CPU','TRANSPOSE_CPU'))]
 if (out/'callbacks.csv').is_file():
  groups={}
  with (out/'callbacks.csv').open() as f:
   for row in csv.DictReader(f):
    group=groups.setdefault(row['profile'],{'callbacks':0,'frames':0,'wall_overruns':0,'cpu_overruns':0,'minimum_callback_frames':a.block,'maximum_callback_frames':0,'first':row,'last':row})
    group['callbacks']+=1;group['frames']+=int(row['frames']);group['wall_overruns']+=int(row['wall_overrun']);group['cpu_overruns']+=int(row['cpu_overrun']);group['minimum_callback_frames']=min(group['minimum_callback_frames'],int(row['frames']));group['maximum_callback_frames']=max(group['maximum_callback_frames'],int(row['frames']));group['last']=row
    expected=1000*int(row['frames'])/float(row['rate'])
    assert abs(float(row['budget_ms'])-expected)<1e-10
    assert int(row['wall_overrun'])==int(float(row['wall_ms'])>expected)
    assert int(row['cpu_overrun'])==int(float(row['cpu_ms'])>expected)
  record['callback_groups']=groups;record['cpu_budget_pass']=all(g['cpu_overruns']==0 for g in groups.values());record['wall_budget_pass']=all(g['wall_overruns']==0 for g in groups.values());record['callbacks_sha256']=sha(out/'callbacks.csv')
 def fields(line):
  result={}
  for token in line.split()[1:]:
   if '=' in token:
    k,v=token.split('=',1)
    try:result[k]=int(v)
    except ValueError:
     try:result[k]=float(v)
     except ValueError:result[k]=v
  return result
 record['resources']=[fields(line) for line in lines if line.startswith('PROCESS_RESOURCES')]
 if record['resources']:
  rs=record['resources']
  record['resource_observation']={key:{'initial':rs[0][key],'final':rs[-1][key],'maximum':max(r[key] for r in rs),'final_minus_initial':rs[-1][key]-rs[0][key]} for key in ['resident_bytes','physical_footprint_bytes']}
 record['latency_observations']=[fields(line) for line in lines if line.startswith('LATENCY ')]
 record['host_run_times']=[fields(line) for line in lines if line.startswith(('HOST_RUN_START','HOST_RUN_END'))]
 record['passed']=record.get('exit_code')==0 and record['plugin_unchanged'] and (a.observe_only or record.get('cpu_budget_pass',False))
 (out/'result.json').write_text(json.dumps(record,indent=2)+'\n')
 print(json.dumps({'out':str(out),'passed':record['passed'],'cpu_budget_pass':record.get('cpu_budget_pass'),'wall_budget_pass':record.get('wall_budget_pass'),'summary':record['summary']},indent=2))
 return 0 if record['passed'] else 1
if __name__=='__main__':raise SystemExit(main())
