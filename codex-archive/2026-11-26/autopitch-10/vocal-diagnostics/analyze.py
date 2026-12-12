#!/usr/bin/env python3
"""Descriptive diagnostics of frozen traces. Does not modify production or fit lag/thresholds."""
import array, bisect, collections, csv, hashlib, itertools, json, math, statistics, wave
from pathlib import Path

BASE = Path(__file__).resolve().parents[1]
OUT = Path(__file__).resolve().parent
PLAN = {
    'purpose': 'Post-score descriptive root-cause diagnostics; no production tuning or exclusions in primary results.',
    'boundary_distance_seconds': [0.05, 0.1, 0.2],
    'boundary_definition': 'Distance to nearest annotation frame marked voiced. Clip edges are not automatically voiced boundaries. after_offset/before_onset uses nearest voiced frame direction.',
    'energy': '20 ms source-centred RMS, truncated at source edges; fixed dBFS bands below -60, -60..-40, -40..-20, >=-20; not acceptance thresholds.',
    'error_bins': ['dropout', 'within20', '20_to_50', '50_to_200', 'octave_within50', 'other_above200'],
    'timing': 'Original schema1 traces; causal untouched; nominal centres receive exactly minus one source sample. No fitted lag.',
}

def pct(values, p):
    values = sorted(values)
    if not values: return None
    f = (len(values)-1)*p; i = int(f)
    return values[i] + (values[min(i+1,len(values)-1)]-values[i])*(f-i)

def energy_label(db):
    return 'below_-60' if db < -60 else '-60_to_-40' if db < -40 else '-40_to_-20' if db < -20 else 'at_least_-20'

def main():
    (OUT/'diagnostic-plan.json').write_text(json.dumps(PLAN,indent=2)+'\n')
    manifest = list(csv.DictReader((BASE/'vocal-traces/manifest.csv').open()))
    assert {r.get('center_schema') for r in manifest} == {None}
    schema=json.loads((BASE/'vocal-traces/timing-schema.json').read_text());assert schema['schema_version']==1
    metadata = {r['track_id']:r for r in csv.DictReader((BASE/'corpus/vocadito_metadata.csv').open())}
    per_clip=[]; audio=[]; aggregate={}; hashlist={}
    for clip in range(1,41):
        name=f'vocadito_{clip}'
        records=[r for r in manifest if r['clip']==name]
        with wave.open(str(BASE/f'corpus/Audio/{name}.wav')) as w:
            assert w.getnchannels()==1 and w.getsampwidth()==2
            rate=w.getframerate(); samples=array.array('h',w.readframes(w.getnframes()))
        duration=len(samples)/rate
        prefix=[0]+list(itertools.accumulate(float(x)*float(x) for x in samples))
        refs=[(float(t),float(h)) for t,h in csv.reader((BASE/f'corpus/Annotations/F0/{name}_f0.csv').open()) if float(t)<=duration]
        voiced_times=[t for t,h in refs if h>0]
        pitches=[h for t,h in refs if h>0]
        rms=math.sqrt(prefix[-1]/len(samples))/32768
        audio.append(dict(clip=name,metadata=metadata[str(clip)],seconds=duration,peak=max(map(abs,samples))/32768,rms_dbfs=20*math.log10(max(rms,1e-15)),f0_min=min(pitches),f0_p05=pct(pitches,.05),f0_median=statistics.median(pitches),f0_p95=pct(pitches,.95),f0_max=max(pitches),ref_voiced=len(pitches),ref_unvoiced=len(refs)-len(pitches),below90=sum(h<90 for h in pitches),below128=sum(h<128 for h in pitches),above850=sum(h>850 for h in pitches)))
        features=[]
        for t,h in refs:
            j=bisect.bisect_right(voiced_times,t)
            prev=t-voiced_times[j-1] if j else math.inf
            nxt=voiced_times[j]-t if j<len(voiced_times) else math.inf
            distance=min(prev,nxt)
            band='within50ms' if distance<=.05 else '50_to_100ms' if distance<=.1 else '100_to_200ms' if distance<=.2 else 'beyond200ms'
            side='after_offset' if prev<=nxt else 'before_onset'
            a=max(0,int(t*rate)-round(.01*rate)); b=min(len(samples),int(t*rate)+round(.01*rate))
            db=10*math.log10(max((prefix[b]-prefix[a])/max(1,b-a)/(32768**2),1e-30))
            features.append((band,side,energy_label(db),db))
        for record in records:
            profile=record['profile']; path=BASE/f'vocal-traces/{name}-{profile}.csv'
            trace=list(csv.DictReader(path.open()));hashlist[path.name]=hashlib.sha256(path.read_bytes()).hexdigest()
            bases={'causal_as_of':'end_seconds','nominal_window_center':'nominal_center_seconds'}
            if profile=='Extreme':bases['nominal_fast_window_center']='nominal_fast_center_seconds'
            for basis,column in bases.items():
                times=[float(r[column])-(1/rate if basis!='causal_as_of' else 0) for r in trace]
                key=profile+'/'+basis
                agg=aggregate.setdefault(key,dict(errors=collections.Counter(),boundary={},energy={},direction={},long_false_runs=[],false_hz=[],false_confidence=[]))
                errors=collections.Counter(); run=[]; runs=[]
                def finish_run():
                    if run:
                        runs.append({'clip':name,'start':run[0][0],'end':run[-1][0], 'duration':run[-1][0]-run[0][0]+256/rate,'frames':len(run),'median_pred_hz':statistics.median(x[1] for x in run),'median_dbfs':statistics.median(x[2] for x in run)})
                        run.clear()
                for (t,ref), (band,side,eband,db) in zip(refs,features):
                    j=bisect.bisect_right(times,t)-1
                    row=trace[j] if j>=0 else None
                    pred=float(row['frequency_hz']) if row and row['voiced']=='1' else 0
                    if ref>0:
                        finish_run()
                        if not pred:err='dropout'
                        else:
                            cents=1200*math.log2(pred/ref);abs_err=abs(cents)
                            err='within20' if abs_err<=20 else '20_to_50' if abs_err<=50 else '50_to_200' if abs_err<=200 else 'octave_within50' if abs(math.remainder(cents,1200))<=50 else 'other_above200'
                        errors[err]+=1;agg['errors'][err]+=1
                    else:
                        for field,value in [('boundary',band),('energy',eband),('direction',side+'/'+band)]:
                            counter=agg[field].setdefault(value,collections.Counter());counter['reference_unvoiced']+=1;counter['false_voiced']+=bool(pred)
                        if pred:
                            agg['false_hz'].append(pred);agg['false_confidence'].append(float(row['confidence']))
                        if pred and band=='beyond200ms':run.append((t,pred,db))
                        else:finish_run()
                finish_run()
                agg['long_false_runs'].extend(runs)
                per_clip.append(dict(clip=name,profile=profile,time_basis=basis,errors=errors,long_false_runs=sorted(runs,key=lambda r:-r['duration'])[:3]))
        print(name,'complete',flush=True)
    for agg in aggregate.values():
        agg['long_false_runs']=sorted(agg['long_false_runs'],key=lambda r:-r['duration'])[:12]
        for field in ('false_hz','false_confidence'):
            v=agg.pop(field);agg[field+'_median']=statistics.median(v) if v else None
        for field in ('boundary','energy','direction'):
            for counts in agg[field].values():counts['false_alarm']=counts['false_voiced']/counts['reference_unvoiced']
    result=dict(plan=PLAN,aggregate=aggregate,audio=audio,per_clip=per_clip,trace_sha256=hashlist)
    (OUT/'results.json').write_text(json.dumps(result,indent=2)+'\n')
    print('DONE',flush=True)

if __name__=='__main__':main()
