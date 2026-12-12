from pathlib import Path
import csv,json,math,hashlib,datetime
b=Path(__file__).resolve().parent
out={'scope':'Read-only diagnostic of two already-observed independent generalization regressions. Frozen R5/R6 actual Extreme engine, no production change or retuning. Noise0.60 is present throughout. Not a new holdout.','created_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'instrumentation':{},'cases':[]}
def error(hz):return 1200*math.log2(float(hz)/311.127)
for rev in ['r5','r6']:
 old=list(csv.DictReader((b/f'dual-tracker-{rev}.csv').open()));new=list(csv.DictReader((b/f'dual-tracker-instrumented-{rev}.csv').open()))
 assert len(old)==len(new)==1196
 changes=sum(any(o[k]!=n[k] for k in o) for o,n in zip(old,new));assert changes==0
 out['instrumentation'][rev]={'rows':len(new),'changed_original_trace_rows':changes,'binary_sha256_after':hashlib.sha256((b/f'dual_tracker_{rev}').read_bytes()).hexdigest(),'instrumented_binary_sha256':hashlib.sha256((b/f'dual_tracker_instrumented_{rev}').read_bytes()).hexdigest()}
 for seed in ['1940699185','430445108']:
  rows=[r for r in new if r['seed']==seed and r['scored']=='1'];assert len(rows)==263
  item={'revision':rev,'seed':int(seed),'frames':len(rows),'metrics':{}}
  for prefix in ['full','fast','current_selected','published']:
   errors=[error(r[prefix+'_hz']) for r in rows];bad=[r for r,e in zip(rows,errors) if abs(e)>50]
   item['metrics'][prefix]={'within50cents':len(rows)-len(bad),'max_abs_cents':max(map(abs,errors)),'bad_frames':len(bad),'bad_confidence_range':[min(float(r[prefix+'_confidence']) for r in bad),max(float(r[prefix+'_confidence']) for r in bad)] if bad else None}
  bad=[r for r in rows if abs(error(r['fast_hz']))>50]
  item['bad_frame_initial_yin_within50cents']=sum(abs(error(24000/float(r['diag_firstLag'])))<=50 for r in bad)
  item['bad_frame_completed_reacquisition_releases']=sum(int(r['diag_released']) for r in bad)
  item['bad_frames_with_longer_period_override']=sum(r['diag_firstBest']!=r['diag_chosenBest'] for r in bad)
  item['bad_frame_evidence']=bad
  out['cases'].append(item)
out['conclusions']=[
'R6 full tracker is correct on263/263 scored frames for both seeds. Fast, selected and publicly latched results share the errors, because the actual selector prefers voiced fast output above the115Hz full-tracker bass region.',
'All38 R6 erroneous scored frames start from an initial YIN candidate within50cents. The longer-period evidence scan sometimes prefers3T overT under this noise; folding rawF0/3 produces2F0/3 (~207Hz). This folded pitch has no supporting local YIN dip and is emitted while one-window confirmation is still pending.',
'The207Hz altered prior can then admit anF0/2 candidate without octave folding. The subsequent correctF0 is folded down until bounded reacquisition completes. In the longer seed1940699185 failure the release restores the correct pitch; no erroneous scored frame was a completed release.',
'Wrong fast confidence is high (.87655 to .91370), overlaps or exceeds correct full confidence, and is CMNDF periodicity confidence rather than calibrated probability of the selected fundamental. A generic higher confidence threshold or maximum-confidence tracker choice is not justified by this evidence.',
'This is a remaining heavy-noise stationary-note regression introduced by longer-period evidence selection and its interaction with octave folding. It is separate from real-vocal corpus results and from the pendingR8 grain fix.']
out['principled_followup_candidates_not_implemented']=[
'Require independent YIN support for the actual emitted folded frequency; a continuity transform should not manufacture a new2F0/3 pitch absent a local dip.',
'Keep raw multiple-period ambiguity explicit while confirmation is pending, and retain a separately supported current/first-period hypothesis rather than silently converting a3T candidate into an octave-folded nonperiod.',
'When simultaneously available full/fast trackers disagree by a harmonic ratio, assess common-period evidence and transition latency, not only scalar confidence; preserve fast onset and genuine wide-interval acquisition.',
'Validate any future policy on independently generated stationary high-noise notes across frequencies/rates/seeds, true octave/fifth jumps, missing fundamental and strong2nd/3rd harmonics, glissandi, silence and latency limits. Freeze those gates before another corpus run.']
(b/'dual-tracker-diagnostic-summary.json').write_text(json.dumps(out,indent=2)+'\n')
print(json.dumps([{k:v for k,v in x.items() if k!='bad_frame_evidence'} for x in out['cases']],indent=2))
