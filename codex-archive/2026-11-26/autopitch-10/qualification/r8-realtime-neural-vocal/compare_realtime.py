#!/usr/bin/env python3
"""Keep every R8 paired result; assert the logical neural-OFF control matches R8 main."""
from pathlib import Path
import argparse,csv,hashlib,json,math,statistics
HERE=Path(__file__).resolve().parent
PROFILES=('Ultra','Range');EXPECTED={(f'vocadito_{i}',p) for i in range(1,41) for p in PROFILES}
COMMON=('end_sample','end_seconds','nominal_center_seconds','nominal_fast_center_seconds','voiced','frequency_hz','confidence','target_midi','applied_cents')
METRICS=('rpa50','rpa20','rca50','voicing_recall','voicing_false_alarm','voicing_precision','pitch_accuracy50_when_both_voiced','gross_error200_when_both_voiced','octave_error_when_both_voiced')
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def read(p):return list(csv.DictReader(p.open()))
def distribution(values):
 s=sorted(values)
 return {'count':len(s),'mean':statistics.fmean(s),'median':statistics.median(s),'p95':s[min(len(s)-1,math.ceil(.95*len(s))-1)],'p99':s[min(len(s)-1,math.ceil(.99*len(s))-1)],'max':s[-1]}
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--reference-traces',type=Path,required=True);p.add_argument('--reference-metrics',type=Path,required=True);p.add_argument('--reference-provenance',type=Path,required=True);args=p.parse_args()
 build=json.loads((HERE/'build-provenance.json').read_text());refprov=json.loads(args.reference_provenance.read_text())
 assert refprov['commit']==build['source_commit'],'R8 reference must be the same production commit'
 assert refprov['sha256_before']==refprov['sha256_after']==build['reference_main_evaluator_sha256']
 assert sha(args.reference_traces/'manifest.csv')==refprov['manifest_sha256']
 assert sha(args.reference_metrics)==refprov['metrics_sha256']
 mainmetrics=json.loads(args.reference_metrics.read_text());assert mainmetrics['complete_40_clips_4_profiles']
 paired={mode:json.loads((HERE/('metrics-'+mode+'.json')).read_text()) for mode in ['off','on']}
 assert all(x['complete_40_clips_2_profiles'] for x in paired.values())
 manifests={mode:read(HERE/'traces'/mode/'manifest.csv') for mode in ['off','on']}
 for mode,rows in manifests.items():
  assert len(rows)==len(EXPECTED) and {(r['clip'],r['profile']) for r in rows}==EXPECTED
  assert all(r['non_realtime']=='0' and r['model_present']=='1' and r['finite']=='1' and r['neural_contract']=='1' for r in rows)
  assert all(r['neural_enabled']==('0' if mode=='off' else '1') for r in rows)
 # Exact equality is a control, not a fitted tolerance or a selected subset.
 control=[]
 for clip,profile in sorted(EXPECTED):
  name=f'{clip}-{profile}.csv';old=read(args.reference_traces/name);new=read(HERE/'traces/off'/name)
  differences=[]
  for index,(a,b) in enumerate(zip(old,new)):
   fields=[key for key in COMMON if a[key]!=b[key]]
   if fields:differences.append({'row':index,'fields':fields,'main':{k:a[k] for k in fields},'realtime_off':{k:b[k] for k in fields}})
  control.append({'clip':clip,'profile':profile,'main_rows':len(old),'rt_off_rows':len(new),'identical':len(old)==len(new) and not differences,'differences':differences})
 key=lambda r,clip:tuple(r[k] for k in (('clip','profile','time_basis','scope') if clip else ('profile','time_basis','scope')))
 comparisons={}
 for name,isclip in [('summary',False),('per_clip',True)]:
  off={key(r,isclip):r for r in paired['off'][name]};on={key(r,isclip):r for r in paired['on'][name]};assert off.keys()==on.keys();rows=[]
  for k,n in sorted(on.items()):
   o=off[k];od,nd=(o,n) if isclip else (o['micro'],n['micro'])
   for field in ['frames','ref_voiced','ref_unvoiced','excluded_outside_range']:assert od[field]==nd[field]
   r={field:n[field] for field in (('clip','profile','time_basis','scope') if isclip else ('profile','time_basis','scope'))}
   r['denominators']={field:nd[field] for field in ['ref_voiced','ref_unvoiced','excluded_outside_range']}
   for weighting in (['metrics'] if isclip else ['macro','micro']):
    a,b=(o,n) if isclip else (o[weighting],n[weighting]);r[weighting]={m:{'rt_off':a[m],'rt_on':b[m],'delta_percentage_points':None if a[m] is None or b[m] is None else 100*(b[m]-a[m])} for m in METRICS}
   rows.append(r)
  comparisons[name]=rows
 timing={};pairs=read(HERE/'traces/paired-manifest.csv');assert len(pairs)==80 and {(r['clip'],r['profile']) for r in pairs}==EXPECTED
 for profile in PROFILES:
  rows=[r for clip,p in sorted(EXPECTED) if p==profile for r in read(HERE/'traces/timing'/f'{clip}-{p}.csv')]
  timing[profile]={k:distribution([float(r[k]) for r in rows]) for k in ['wake_lateness_seconds','pair_deadline_lateness_seconds']}
  for mode in ['off','on']:timing[profile][mode+'_processBlock_wall_seconds']=distribution([float(r[mode+'_finish_seconds'])-float(r[mode+'_start_seconds']) for r in rows])
  timing[profile]['pair_deadline_misses']=sum(float(r['pair_deadline_lateness_seconds'])>0 for r in rows)
 totals={mode:{k:sum(int(r[k]) for r in rows) for k in ['inferred','consumed','used_for_fusion','stale_rejected']} for mode,rows in manifests.items()}
 declines=[r for r in comparisons['per_clip'] if r['metrics']['rpa50']['delta_percentage_points'] is not None and r['metrics']['rpa50']['delta_percentage_points']<0]
 result={'scope':'Same frozenR8 actual processors, realtime asynchronous Neural Pitch OFF/ON feature path, all40 public clips×Ultra/Range. No tuning.','source_commit':build['source_commit'],'logical_rt_off_equals_r8_main':all(r['identical'] for r in control),'logical_control':control,'identical_annotation_denominators':True,**comparisons,'all_rpa50_declines':sorted(declines,key=lambda x:x['metrics']['rpa50']['delta_percentage_points']),'actual_neural_totals':totals,'timing':timing,'reference_provenance_sha256':sha(args.reference_provenance),'limitations':['Paced paired command-line stream, no DAW/device deadline or perceptual quality claim.','Logical-end causal scoring excludes actualwake/processwalltime; recorded separately.','NeuralON also enables StudioYIN fusion path, so changes are whole-feature effects, not isolated CNN attribution.','Pending worker scheduling is nondeterministic; this is one registered condition.','Public regression labels describe sungF0, not intended correction; all clip declines retained.']}
 (HERE/'comparison.json').write_text(json.dumps(result,indent=2)+'\n')
 if not result['logical_rt_off_equals_r8_main']:raise RuntimeError('R8 logicalOFF equivalence failed; differences preserved, do not reinterpret as a neural effect')
 print('ExactR8OFF control passed80/80; paired metrics/timing/declines saved.')
if __name__=='__main__':main()
