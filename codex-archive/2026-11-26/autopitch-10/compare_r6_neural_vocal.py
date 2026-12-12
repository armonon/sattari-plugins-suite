#!/usr/bin/env python3
"""Compare the complete offline R6 neural/fused run with frozen R6 neural-off."""
from pathlib import Path
import argparse, hashlib, json, re

BASE = Path(__file__).resolve().parent
METRICS = ('rpa50', 'rpa20', 'rca50', 'voicing_recall', 'voicing_false_alarm',
           'voicing_precision', 'pitch_accuracy50_when_both_voiced',
           'gross_error200_when_both_voiced', 'octave_error_when_both_voiced')
KEYS = ('profile', 'time_basis', 'scope')

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--metrics', type=Path, required=True)
    parser.add_argument('--out', type=Path, default=BASE / 'qualification/r6-neural-vocal/neural-off-on-comparison.json')
    args = parser.parse_args()
    baseline_path = BASE / 'vocal-metrics-r6.json'
    old, new = json.loads(baseline_path.read_text()), json.loads(args.metrics.read_text())
    assert old['complete_40_clips_4_profiles'] and new['complete_40_clips_4_profiles']
    assert {r['time_basis'] for r in new['summary']} == {'causal_as_of'}
    key = lambda row, clip=False: tuple(row[k] for k in (('clip',) + KEYS if clip else KEYS))
    def compare(name, clip=False):
        previous = {key(r, clip): r for r in old[name] if r['time_basis'] == 'causal_as_of'}
        current = {key(r, clip): r for r in new[name]}
        assert previous.keys() == current.keys()
        result = []
        for k, n in sorted(current.items()):
            o = previous[k]
            row = {field: n[field] for field in (('clip',) + KEYS if clip else KEYS)}
            od, nd = (o, n) if clip else (o['micro'], n['micro'])
            for field in ['ref_voiced', 'ref_unvoiced', 'excluded_outside_range', 'frames']:
                assert od[field] == nd[field], (k, field)
            row['denominators'] = {field: nd[field] for field in ['ref_voiced', 'ref_unvoiced', 'excluded_outside_range']}
            for weighting in (['metrics'] if clip else ['macro', 'micro']):
                om, nm = (o, n) if clip else (o[weighting], n[weighting])
                row[weighting] = {metric: {'neural_off': om[metric], 'offline_neural_on': nm[metric],
                                         'delta_percentage_points': None if om[metric] is None or nm[metric] is None else 100. * (nm[metric] - om[metric])}
                                  for metric in METRICS}
                row[weighting]['median_abs_cents_when_both_voiced'] = {'neural_off': om['median_abs_cents'], 'offline_neural_on': nm['median_abs_cents']}
            result.append(row)
        return result
    summary, clips = compare('summary'), compare('per_clip', True)
    log = (BASE / 'qualification/r6-neural-vocal/run.log').read_text()
    pattern = r'NEURAL clip=(vocadito_\d+) profile=(\w+) model=(\d+) inferred=(\d+) consumed=(\d+) used=(\d+) stale=(\d+)'
    diagnostics = [{'clip': m[0], 'profile': m[1], **dict(zip(['model_present', 'inferred', 'consumed', 'used_for_fusion', 'stale_rejected'], map(int, m[2:])))} for m in re.findall(pattern, log)]
    expected = {(f'vocadito_{i}', p) for i in range(1, 41) for p in ['Studio', 'Extreme', 'Ultra', 'Range']}
    assert len(diagnostics) == 160 and {(d['clip'], d['profile']) for d in diagnostics} == expected
    assert all(d['model_present'] and d['inferred'] > 0 and d['consumed'] > 0 for d in diagnostics)
    declines = [r for r in clips if r['metrics']['rpa50']['delta_percentage_points'] is not None and r['metrics']['rpa50']['delta_percentage_points'] < 0.]
    declines.sort(key=lambda r: r['metrics']['rpa50']['delta_percentage_points'])
    result = {'scope': 'Frozen R6 actual processor, neural off versus synchronous offline Neural Pitch fusion, all 40 public regression clips and all four profiles; no corpus tuning.',
              'timing': 'Causal-as-of-input-end only. Nominal YIN-centre columns are deliberately not scored for neural/fused estimates. Offline synchronous inference is not realtime operating evidence.',
              'denominators_identical': True, 'summary': summary, 'per_clip': clips,
              'all_rpa50_declines': declines, 'actual_model_diagnostics': diagnostics,
              'baseline_metrics_sha256': hashlib.sha256(baseline_path.read_bytes()).hexdigest(),
              'offline_neural_metrics_sha256': hashlib.sha256(args.metrics.read_bytes()).hexdigest(),
              'limitations': ['This remains R6 feature evidence, not R7 qualification.', 'F0 labels describe sung pitch, not intended correction targets.', 'No perceptual quality, listening verdict, realtime scheduling, physical DAW/device, or release score follows from these detector metrics.', 'Median cents is conditional on both reference and prediction being voiced.']}
    args.out.write_text(json.dumps(result, indent=2) + '\n')
    for r in summary:
        if r['scope'] == 'all_reference':
            print(r['profile'], 'macro RPA50', r['macro']['rpa50'], 'macro VFA', r['macro']['voicing_false_alarm'])

if __name__ == '__main__': main()
