"""Summarize frozen-v8 host-API duration/timing observations; never change gates."""
from pathlib import Path
import json,re,sys,time,math
base=Path(__file__).resolve().parent
kind=sys.argv[1] if len(sys.argv)>1 else 'quiet'
if kind not in ('quiet','stress'):raise SystemExit('expected quiet or stress')
stems=(['candidate-r4-au-arm64-soak-30s-qos-default','candidate-r4-au-arm64-transpose-soak-30s-48000Hz-qos-default','candidate-r4-au-arm64-transpose-soak-30s-96000Hz-qos-user-interactive'] if kind=='quiet' else ['candidate-r4-au-arm64-soak-1800s-qos-default','candidate-r4-au-arm64-transpose-soak-1800s-48000Hz-qos-default'])
def number(s):
 try:return int(s)
 except ValueError:
  try:return float(s)
  except ValueError:return s
wanted={'HOST_THREAD','HOST_RUN_START','HOST_RUN_END','SOAK','SOAK_CPU','SOAK_BATCH','SOAK_BATCH_CPU','TRANSPOSE_SOAK','TRANSPOSE_CPU','TRANSPOSE_SEGMENT','SUMMARY'}
runs=[]
for stem in stems:
 p=base/(stem+'.json');log=base/(stem+'.log')
 if not p.exists():raise SystemExit('incomplete: '+str(p))
 record=json.loads(p.read_text()); rows={key:[] for key in wanted}
 for line in log.read_text().splitlines():
  key=line.split(' ',1)[0]
  if key in wanted:rows[key].append({k:number(v) for k,v in re.findall(r'([A-Za-z0-9_]+)=([^\s]+)',line)})
 start=rows['HOST_RUN_START'][0];end=rows['HOST_RUN_END'][0]
 if start['kind']=='four-profile':
  callbacks=math.ceil(start['audio_seconds']*start['rate']/start['block'])
  for row in rows['SOAK']:row['callbacks']=callbacks;row['wall_budget_exceedance_fraction']=row['late_callbacks']/callbacks
  rows['SOAK_BATCH'][0]['batches']=callbacks;rows['SOAK_BATCH'][0]['wall_budget_exceedance_fraction']=rows['SOAK_BATCH'][0]['late_batches']/callbacks
 else:
  callbacks=sum(math.ceil(x['seconds']*start['rate']/start['block']) for x in rows['TRANSPOSE_SEGMENT'])
  rows['TRANSPOSE_SOAK'][0]['callbacks']=callbacks;rows['TRANSPOSE_SOAK'][0]['wall_budget_exceedance_fraction']=rows['TRANSPOSE_SOAK'][0]['late_callbacks']/callbacks
 runs.append({'record':p.name,'log':log.name,'record_provenance':record,'parsed':{k:v for k,v in rows.items() if v},'unix_start':start['unix_seconds'],'unix_end':end['unix_seconds']})
summary={'kind':kind,'candidate':'candidate-r4','generated_epoch':time.time(),'complete':True,'all_harness_health_assertions_passed':all(x['record_provenance']['exit_code']==0 for x in runs),'assertions':sum(x['parsed']['SUMMARY'][0]['checks'] for x in runs),'failures':sum(x['parsed']['SUMMARY'][0]['failures'] for x in runs),'all_package_binaries_unchanged':all(x['record_provenance']['unchanged_package_binary'] for x in runs),'scope':[
'Actual path-loaded native AU, synthetic deterministic inputs, native arm64. No installed bundle altered. No audio device or DAW involved.',
'Callback wall and caller-thread CPU times measure AudioUnitRender duration, including first render. Host automation, segment analysis, wake-up scheduling error and device I/O deadlines are outside those callback measurements.',
'Caller-thread CPU clock excludes work delegated to other threads. Wall-minus-CPU includes waiting, descheduling and delegation; it does not isolate a cause.',
'Health assertions do not silently convert callback budget exceedances into failures or passes. Every measured wall and CPU exceedance remains reported separately.',
'The four-profile process renders four instances serially per callback interval; Transpose has its own process/render thread and distinct callback budget.',
'Inherited QoS33 is USER_INTERACTIVE. Explicit user-interactive request in the96k pilot does not establish a different observed scheduling class.',
'No discarded plugin prerender/warm-up. Initial expected output latency is allowed by silence checks; settled pitch/envelope analysis excludes first2s of each segment.',
'Envelope observation uses approximately1ms grid and Gaussian markers. It complements separate strict mixed-material timing gates; it is not sample-exact timing or listening acceptance.'
], 'load_condition':('Team-owned build/render/DSP jobs finished and held by parent before sequential pilots. Ordinary OS/apps background activity was not controlled.' if kind=='quiet' else 'Two host processes ran concurrently: four-profile48k plus repeated-Transpose48k, totaling five active plugin instances. No other team-owned build/DSP workload; ordinary OS/apps background activity uncontrolled.'), 'runs':runs}
if kind=='stress':summary['simultaneous_overlap_seconds']=max(0,min(x['unix_end'] for x in runs)-max(x['unix_start'] for x in runs));summary['aggregate_plugin_audio_seconds']=sum(x['parsed']['HOST_RUN_START'][0]['audio_seconds']*x['parsed']['HOST_RUN_START'][0]['instances'] for x in runs)
path=base/f'candidate-r4-{kind}-paced-summary.json';path.write_text(json.dumps(summary,indent=2)+'\n');print(json.dumps({'path':str(path),'assertions':summary['assertions'],'failures':summary['failures'],'unchanged':summary['all_package_binaries_unchanged']}))
