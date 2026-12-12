from pathlib import Path
import json,csv,math
b=Path(__file__).resolve().parent

def parse(path):
 context={};rows={}
 for line in path.read_text().splitlines():
  tokens=line.split()
  if not tokens:continue
  fields=dict(x.split('=',1) for x in tokens[1:] if '=' in x)
  if tokens[0]=='GENERALIZATION':context=fields
  elif tokens[0] in ['PASS','FAIL'] and 'rate' in fields:
   item={**context,**fields,'pass':tokens[0]=='PASS'};key=tuple(item.get(k,'') for k in ['rate','profile','frequency','seed','case']);assert key not in rows
   rows[key]=item
 return rows

def compare(base,new):
 assert base.keys()==new.keys()
 items=[]
 for k,n in new.items():
  o=base[k]; oc,ot=map(int,o['correct'].split('/'));nc,nt=map(int,n['correct'].split('/'));assert ot==nt
  delta=float(n['last_wrong_ms'])-float(o['last_wrong_ms'])
  items.append({'case':dict(zip(['rate','profile','frequency','seed','case'],k)),'baseline_pass':o['pass'],'candidate_pass':n['pass'],'correct_baseline':oc,'correct_candidate':nc,'frames':nt,'last_wrong_delta_ms':delta,'baseline_last_wrong_ms':float(o['last_wrong_ms']),'candidate_last_wrong_ms':float(n['last_wrong_ms']),'baseline_worst_cents':float(o['worst_cents']),'candidate_worst_cents':float(n['worst_cents'])})
 return {'total':len(items),'baseline_pass':sum(x['baseline_pass'] for x in items),'candidate_pass':sum(x['candidate_pass'] for x in items),'rescued':[x for x in items if not x['baseline_pass'] and x['candidate_pass']],'new_failed':[x for x in items if x['baseline_pass'] and not x['candidate_pass']],'accuracy_declines':[x for x in items if x['correct_candidate']<x['correct_baseline']],'accuracy_improvements':[x for x in items if x['correct_candidate']>x['correct_baseline']],'later_last_wrong':[x for x in items if x['last_wrong_delta_ms']>.001],'earlier_last_wrong':[x for x in items if x['last_wrong_delta_ms']<-.001],'max_later_delta_ms':max(x['last_wrong_delta_ms'] for x in items),'cases':items}
result={'scope':'Frozen scratch policies; no corpus or production changes. Reused synthetic regressions, no longer an unseen check; no gates changed.','policies':{}}
for p in ['hold_prior','supported_first']:
 item={}
 for mode,baseline in [('development',b.parent/'reacquisition-candidate-08-arm64.log'),('generalization',b.parent/'reacquisition-generalization-once.log')]:
  item[mode]=compare(parse(baseline),parse(b/p/(mode+'-arm64.log')))
 rows=list(csv.DictReader((b/p/'actual.csv').open()));item['actual_engine']=[]
 for seed in ['1940699185','430445108']:
  rs=[r for r in rows if r['seed']==seed and r['scored']=='1'];errors=[abs(1200*math.log2(float(r['published_hz'])/311.127)) for r in rs]
  item['actual_engine'].append({'seed':int(seed),'within50c':sum(x<=50 for x in errors),'frames':len(errors),'worst_cents':max(errors)})
 result['policies'][p]=item
result['between_policy']={m:compare(parse(b/'hold_prior'/(m+'-arm64.log')),parse(b/'supported_first'/(m+'-arm64.log'))) for m in ['development','generalization']}
(b/'comparison-arm64.json').write_text(json.dumps(result,indent=2)+'\n')
for p,r in result['policies'].items():
 for m in ['development','generalization']:
  x=r[m];print(p,m,'pass',x['candidate_pass'],'/',x['total'],'newfail',len(x['new_failed']),'accuracydeclines',len(x['accuracy_declines']),'later',len(x['later_last_wrong']),'maxdelay',x['max_later_delta_ms'])
  for y in x['later_last_wrong'][:5]:print(' DELAY',y)
print('between',[(m,len(x['accuracy_declines']),len(x['later_last_wrong']),x['max_later_delta_ms']) for m,x in result['between_policy'].items()])
