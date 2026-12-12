#!/usr/bin/env python3
"""Post-hoc diagnosis of the frozen R9 corpus; never changes its primary score."""
from pathlib import Path
import bisect
import csv
import datetime
import hashlib
import json
import math
import statistics

BASE = Path(__file__).resolve().parents[1]
OUT = BASE / 'qualification/r9-voicing-boundary-diagnostic.json'
EDGES = (.05, .1, .2, .5)
LABELS = ('under50ms', '50to100ms', '100to200ms', '200to500ms', 'atLeast500ms')


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def distance(times, at):
    i = bisect.bisect_left(times, at)
    before = at - times[i - 1] if i else math.inf
    after = times[i] - at if i < len(times) else math.inf
    return min(before, after)


def main():
    if OUT.exists():
        raise SystemExit('Refusing to overwrite a diagnostic result')
    assert distance([1., 2.], 0.) == 1.
    assert distance([1., 2.], 1.5) == .5
    assert distance([1., 2.], 3.) == 1.
    assert distance([], 3.) == math.inf
    assert [bisect.bisect_right(EDGES, t) for t in (0., .05, .1, .2, .5)] == list(range(5))
    metrics_path = BASE / 'vocal-metrics-r9.json'
    metrics = json.loads(metrics_path.read_text())
    manifest_path = BASE / 'vocal-traces-r9/manifest.csv'
    records = list(csv.DictReader(manifest_path.open()))
    counts = {}
    details = []
    annotations = {}
    for record in records:
        clip, profile = record['clip'], record['profile']
        annotation = BASE / 'corpus/Annotations/F0' / (clip + '_f0.csv')
        annotations[annotation.name] = sha(annotation)
        duration = int(record['input_frames']) / float(record['rate'])
        reference = [(float(t), float(hz)) for t, hz in csv.reader(annotation.open()) if float(t) <= duration]
        voiced_times = [t for t, hz in reference if hz > 0]
        trace_path = BASE / 'vocal-traces-r9' / (clip + '-' + profile + '.csv')
        assert sha(trace_path) == metrics['trace_sha256'][trace_path.name]
        trace = list(csv.DictReader(trace_path.open()))
        times = [float(x['end_seconds']) for x in trace]
        assert all(a <= b for a, b in zip(times, times[1:]))
        bins = [{'reference_unvoiced': 0, 'false_voiced': 0, 'abs_applied_cents_ge50': 0} for _ in LABELS]
        for t, hz in reference:
            if hz > 0:
                continue
            index = bisect.bisect_right(times, t) - 1
            row = trace[index] if index >= 0 else None
            predicted = bool(row and row['voiced'] == '1' and float(row['frequency_hz']) > 0)
            b = bins[bisect.bisect_right(EDGES, distance(voiced_times, t))]
            b['reference_unvoiced'] += 1
            b['false_voiced'] += predicted
            b['abs_applied_cents_ge50'] += bool(predicted and abs(float(row['applied_cents'])) >= 50.)
        original = next(x for x in metrics['per_clip'] if x['clip'] == clip and x['profile'] == profile and x['time_basis'] == 'causal_as_of' and x['scope'] == 'all_reference')
        assert sum(x['reference_unvoiced'] for x in bins) == original['ref_unvoiced']
        assert sum(x['false_voiced'] for x in bins) == original['false_voiced']
        details.append({'clip': clip, 'profile': profile, 'bins': dict(zip(LABELS, bins))})
        aggregate = counts.setdefault(profile, [{key: 0 for key in bins[0]} for _ in LABELS])
        for source, target in zip(bins, aggregate):
            for key in target:
                target[key] += source[key]
    for profile, bins in counts.items():
        original = next(x['micro'] for x in metrics['summary'] if x['profile'] == profile and x['time_basis'] == 'causal_as_of' and x['scope'] == 'all_reference')
        assert sum(x['reference_unvoiced'] for x in bins) == original['ref_unvoiced']
        assert sum(x['false_voiced'] for x in bins) == original['false_voiced']
        for b in bins:
            b['false_alarm_fraction'] = b['false_voiced'] / b['reference_unvoiced'] if b['reference_unvoiced'] else None
    result = {
        'created_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'source_commit': 'b2fc838797c05e42b11cc6bf9c7c6e203228bba2',
        'classification': 'Post-hoc diagnostic of existing public regression data; no new qualification gate or fitted score',
        'method': 'All original reference-unvoiced timestamps retained. Latest debug prediction with end_seconds <= annotation timestamp, exactly as primary scoring. Group by distance to the nearest reference-voiced annotation in either direction; half-open bins [0,.05), [.05,.1), [.1,.2), [.2,.5), [.5,infinity). No voiced reference gives infinite distance.',
        'limitations': ['Annotation distance is not a measured acoustic onset or offset.', 'Future annotation labels are used only to classify diagnostic bins, never as detector inputs.', 'Bins use pooled frame counts; they are not the original unweighted clip macro metric.', 'False voicing does not by itself prove an audible artifact. Applied cents are debug controls, not a measurement of output pitch.', 'All bins remain in original headline metrics; no exclusions or threshold tuning were made.'],
        'original_denominator_and_false_count_reconciliation': 'passed for all160 clip/profile pairs and all4 aggregate profiles',
        'controls': 'Nearest-reference before/between/after/empty and exact bin-edge checks passed',
        'inputs': {'metrics_sha256': sha(metrics_path), 'manifest_sha256': sha(manifest_path), 'script_sha256': sha(Path(__file__)), 'annotation_sha256': annotations, 'all160_trace_hashes_match_frozen_metrics': True},
        'summary': {profile: dict(zip(LABELS, bins)) for profile, bins in counts.items()},
        'per_clip': details,
    }
    OUT.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({'out': str(OUT), 'summary': result['summary']}, indent=2))


if __name__ == '__main__':
    main()
