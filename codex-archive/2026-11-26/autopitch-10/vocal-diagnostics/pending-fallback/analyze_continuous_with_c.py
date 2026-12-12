from pathlib import Path
import json,statistics,math,collections
b=Path(__file__).resolve().parent

def parse(path):
 context={};rows={};pending=[]
 for line in path.read_text().splitlines():
  toks=line.split();fields=dict(x.split('=',1) for x in toks[1:] if '=' in x)
  if toks[0]=='GENERALIZATION':context=fields
  elif toks[0] in ['PASS','FAIL']:
   item={**context,**fields,'pass':toks[0]=='PASS'};key=tuple(item[k] for k in ['rate','profile','frequency','seed','case']);rows[key]=item
  elif toks[0]=='PENDING':pending.append({**context,**fields})
 return rows,pending
allrows={};result={'scope':'Additional registered continuous/higher-harmonic diagnostic, not a qualification success or unseen holdout. Existing error and timing gates were not changed; every case and decline retained.','policies':{}}
for name in ['baseline','hold_prior','supported_first','supported_fold']:
 rows,pending=parse(b/name/'continuous-arm64.log');assert len(rows)==576;allrows[name]=rows
 groups=collections.defaultdict(lambda:[0,0]);
 for r in rows.values():groups[r['case']][0]+=r['pass'];groups[r['case']][1]+=1
 gaps=[float(r['confidence'])-float(r['current_output_support']) for r in pending]
 error=[abs(1200*math.log2(float(r['output_hz'])/float(r['input_hz']))) for r in pending]
 result['policies'][name]={'passed':sum(r['pass'] for r in rows.values()),'total':len(rows),'by_case':dict(groups),'pending_frames':len(pending),'pending_confidence_minus_current_output_support':{'mean':statistics.mean(gaps),'max':max(gaps),'over_point_one':sum(g>.1 for g in gaps)},'pending_instantaneous_abs_cents':{'mean':statistics.mean(error),'median':statistics.median(error)},'all_case_results':list(rows.values())}
for name in ['hold_prior','supported_first','supported_fold']:
 o,n=allrows['baseline'],allrows[name];changes=[]
 for k,r in n.items():
  old=o[k];oc,frames=map(int,old['correct'].split('/'));nc,nframes=map(int,r['correct'].split('/'));assert frames==nframes
  changes.append({'case':dict(zip(['rate','profile','frequency','seed','case'],k)),'baseline_pass':old['pass'],'candidate_pass':r['pass'],'baseline_correct':oc,'candidate_correct':nc,'frames':frames,'baseline_worst_cents':float(old['worst_cents']),'candidate_worst_cents':float(r['worst_cents']),'baseline_last_wrong_ms':float(old['last_wrong_ms']),'candidate_last_wrong_ms':float(r['last_wrong_ms'])})
 x=result['policies'][name];x['rescued']=[r for r in changes if r['candidate_pass'] and not r['baseline_pass']];x['new_failures']=[r for r in changes if r['baseline_pass'] and not r['candidate_pass']];x['accuracy_declines']=[r for r in changes if r['candidate_correct']<r['baseline_correct']];x['accuracy_improvements']=[r for r in changes if r['candidate_correct']>r['baseline_correct']]
(b/'continuous-comparison-with-c.json').write_text(json.dumps(result,indent=2)+'\n')
for name,r in result['policies'].items():
 print(name,r['passed'],r['total'],'rescues',len(r.get('rescued',[])),'newfail',len(r.get('new_failures',[])),'accuracydecline',len(r.get('accuracy_declines',[])))
 print(r['by_case']);print('confidence',r['pending_confidence_minus_current_output_support'],'error',r['pending_instantaneous_abs_cents'])
 for x in r.get('new_failures',[]):print(' NEWFAIL',x)
