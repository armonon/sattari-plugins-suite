#!/usr/bin/env python3
"""Exact R6/R7 raw telemetry comparison; keep audio-output fields separate."""
from pathlib import Path
import csv, hashlib, json

BASE = Path(__file__).resolve().parent
def sha(path): return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    records = []
    for clip in range(1, 41):
        for profile in ['Studio', 'Extreme', 'Ultra', 'Range']:
            filename = f'vocadito_{clip}-{profile}.csv'
            a, b = [BASE / folder / filename for folder in ['vocal-traces-r6', 'vocal-traces-r7']]
            old, new = list(csv.DictReader(a.open())), list(csv.DictReader(b.open()))
            record = {'clip': clip, 'profile': profile, 'r6_sha256': sha(a), 'r7_sha256': sha(b),
                      'byte_identical': a.read_bytes() == b.read_bytes(), 'r6_rows': len(old), 'r7_rows': len(new),
                      'changed_rows': sum(x != y for x, y in zip(old, new)) + abs(len(old) - len(new))}
            if not record['byte_identical']:
                record['first_changed_rows'] = [{'row': i, 'r6': x, 'r7': y} for i, (x, y) in enumerate(zip(old, new)) if x != y][:20]
                record['fields'] = {k: {'changed': sum(x[k] != y[k] for x, y in zip(old, new)),
                                       'maximum_absolute_numeric_change': max((abs(float(x[k]) - float(y[k])) for x, y in zip(old, new)), default=0.)} for k in old[0]}
            records.append(record)
    old, new = [json.loads((BASE / f'vocal-metrics-r{r}.json').read_text()) for r in [6, 7]]
    assert old['complete_40_clips_4_profiles'] and new['complete_40_clips_4_profiles']
    assert old['raw_trace_center_schema'] == new['raw_trace_center_schema'] == 2
    # output_peak is a render measurement, not a detector-scoring field.
    stripped = [[{k: v for k, v in r.items() if k != 'output_peak'} for r in metrics['per_clip']] for metrics in [old, new]]
    old_manifest, new_manifest = [list(csv.DictReader((BASE / f'vocal-traces-r{r}/manifest.csv').open())) for r in [6, 7]]
    keys = lambda r: (r['clip'], r['profile'])
    old_by_key, new_by_key = [{keys(r): r for r in rows} for rows in [old_manifest, new_manifest]]
    assert old_by_key.keys() == new_by_key.keys()
    output_changes = [{'clip': k[0], 'profile': k[1], 'r6_peak': old_by_key[k]['output_peak'], 'r7_peak': new_by_key[k]['output_peak']} for k in old_by_key if old_by_key[k]['output_peak'] != new_by_key[k]['output_peak']]
    result = {'scope': 'All 160 exact raw pitch/control telemetry traces, identical settings, source-rate audio, schema2. No corpus tuning, fitted lag, or excluded clips.',
              'all_traces_byte_identical': all(r['byte_identical'] for r in records),
              'identical_traces': sum(r['byte_identical'] for r in records), 'trace_count': len(records),
              'summary_metrics_identical': old['summary'] == new['summary'],
              'per_clip_scoring_metrics_identical': stripped[0] == stripped[1],
              'processed_output_peak_changes': output_changes, 'traces': records,
              'limitation': 'Identical detector results retain all R6 corpus and synthetic shortcomings. Audio peak differences alone do not establish perceptual quality. The concurrent R6 neural evaluation is separate offline feature evidence.'}
    (BASE / 'vocal-r6-r7-comparison.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({k: v for k, v in result.items() if k not in ['traces', 'processed_output_peak_changes']}, indent=2))
    return 0 if result['all_traces_byte_identical'] and result['summary_metrics_identical'] and result['per_clip_scoring_metrics_identical'] else 1

if __name__ == '__main__': raise SystemExit(main())
