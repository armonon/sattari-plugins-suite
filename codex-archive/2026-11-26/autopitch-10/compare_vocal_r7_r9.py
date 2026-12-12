#!/usr/bin/env python3
"""Compare frozen actual-processor corpus results without fitting/excluding clips."""
from pathlib import Path
import hashlib,json

BASE=Path(__file__).resolve().parent
METRICS=('rpa50','rpa20','rca50','voicing_recall','voicing_false_alarm',
         'voicing_precision','pitch_accuracy50_when_both_voiced',
         'gross_error200_when_both_voiced','octave_error_when_both_voiced')
KEYS=('profile','time_basis','scope')

def main():
    old=json.loads((BASE/'vocal-metrics-r7.json').read_text())
    new=json.loads((BASE/'vocal-metrics-r9.json').read_text())
    assert old['complete_40_clips_4_profiles'] and new['complete_40_clips_4_profiles']
    assert old['raw_trace_center_schema']==2 and old['secondary_center_adjustment_samples']==0
    assert new['raw_trace_center_schema']==2 and new['secondary_center_adjustment_samples']==0
    def key(row,clip=False):return tuple(row[k] for k in ((('clip',)+KEYS) if clip else KEYS))
    old_summary={key(r):r for r in old['summary']};new_summary={key(r):r for r in new['summary']}
    assert set(old_summary)==set(new_summary)
    summaries=[]
    for k,n in sorted(new_summary.items()):
        o=old_summary[k]
        for field in ['ref_voiced','ref_unvoiced','frames','excluded_outside_range']:
            assert o['micro'][field]==n['micro'][field],(k,field)
        r={field:n[field] for field in KEYS}
        r['denominators']={field:n['micro'][field] for field in ['ref_voiced','ref_unvoiced','excluded_outside_range']}
        for weighting in ['macro','micro']:
            r[weighting]={metric:{'r7':o[weighting][metric],'r9':n[weighting][metric],
                                 'delta_percentage_points':100*(n[weighting][metric]-o[weighting][metric])}
                          for metric in METRICS}
            r[weighting]['median_abs_cents_when_both_voiced']={'r7':o[weighting]['median_abs_cents'],'r9':n[weighting]['median_abs_cents']}
        summaries.append(r)
    old_clip={key(r,True):r for r in old['per_clip']};new_clip={key(r,True):r for r in new['per_clip']}
    assert set(old_clip)==set(new_clip)
    per_clip=[]
    for k,n in sorted(new_clip.items()):
        o=old_clip[k];r={field:n[field] for field in ('clip',)+KEYS}
        for field in ['ref_voiced','ref_unvoiced','excluded_outside_range']:assert o[field]==n[field]
        r['denominators']={field:n[field] for field in ['ref_voiced','ref_unvoiced','excluded_outside_range']}
        r['metrics']={metric:{'r7':o[metric],'r9':n[metric],
                             'delta_percentage_points':None if n[metric] is None or o[metric] is None else 100*(n[metric]-o[metric])}
                     for metric in METRICS}
        per_clip.append(r)
    declines=[r for r in per_clip if r['metrics']['rpa50']['delta_percentage_points'] is not None and r['metrics']['rpa50']['delta_percentage_points']<0]
    declines.sort(key=lambda r:r['metrics']['rpa50']['delta_percentage_points'])
    result={'scope':'Fixed R7/R9 actual-processor comparison on all40 public annotated regression clips. No corpus tuning, per-clip fitted lag, selected subsets, or hidden exclusions.',
            'timestamp_comparison':'Both frozen schema2 centers and causal availability semantics retained unchanged. Primary causal timestamps have no fitted lag.',
            'known_synthetic_regressions':'Known Studio4/264 and severe harmonic/noise213/576 failures remain recorded separately; corpus averages cannot erase them.',
            'denominators_identical':True,'summary':summaries,'per_clip':per_clip,'all_rpa50_declines':declines,
            'limitations':['F0 labels describe sung pitch, not intended correction targets.','Median cents is conditional on both voiced.','Nominal centres are diagnostics, not zero-latency performance; Extreme long/fast views are fixed sensitivities.','No listening or physical DAW qualification follows from these metrics.']}
    assert not (BASE/'vocal-r7-r9-comparison.json').exists(), 'Refuse comparison overwrite'
    result['baseline_metrics_sha256']=hashlib.sha256((BASE/'vocal-metrics-r7.json').read_bytes()).hexdigest()
    result['r9_metrics_sha256']=hashlib.sha256((BASE/'vocal-metrics-r9.json').read_bytes()).hexdigest()
    (BASE/'vocal-r7-r9-comparison.json').write_text(json.dumps(result,indent=2)+'\n')
    for r in summaries:
        if r['scope']=='all_reference':
            m=r['macro'];print(r['profile'],r['time_basis'],'macroRPA50',m['rpa50'],'macroVFA',m['voicing_false_alarm'])
    print('All per-clip RPA50 declines:',len(declines),'(all scopes/timing views, fully listed)')

if __name__=='__main__':main()
