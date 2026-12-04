#!/usr/bin/env python3
"""Score actual Auto Pitch debug traces against the public vocadito F0 labels.
No per-clip lag search or parameter fitting. Primary scoring uses the latest
prediction available at each annotation timestamp. Fixed nominal window-centre
views are secondary diagnostics and are not a zero-latency operating claim.
"""
import argparse
import bisect
import csv
import hashlib
import json
import math
import statistics
from pathlib import Path

COUNTS = ('frames', 'ref_voiced', 'ref_unvoiced', 'pred_voiced', 'true_voiced',
          'false_voiced', 'correct20', 'correct50', 'correct_chroma50',
          'gross200', 'octave_error', 'excluded_outside_range')

def finish(counts, errors):
    def ratio(numerator, denominator):
        return numerator / denominator if denominator else None
    r = dict(counts)
    r.update(voicing_recall=ratio(r['true_voiced'], r['ref_voiced']),
             voicing_false_alarm=ratio(r['false_voiced'], r['ref_unvoiced']),
             voicing_precision=ratio(r['true_voiced'], r['pred_voiced']),
             rpa20=ratio(r['correct20'], r['ref_voiced']),
             rpa50=ratio(r['correct50'], r['ref_voiced']),
             rca50=ratio(r['correct_chroma50'], r['ref_voiced']),
             pitch_accuracy50_when_both_voiced=ratio(r['correct50'], r['true_voiced']),
             gross_error200_when_both_voiced=ratio(r['gross200'], r['true_voiced']),
             gross_error200_per_reference_voiced=ratio(r['gross200'], r['ref_voiced']),
             octave_error_when_both_voiced=ratio(r['octave_error'], r['true_voiced']),
             median_abs_cents=statistics.median(errors) if errors else None,
             mean_abs_cents=statistics.fmean(errors) if errors else None)
    r['_errors'] = errors
    return r


def score(reference, predictions, low=0., high=math.inf):
    times = [x[0] for x in predictions]
    if any(b < a for a, b in zip(times, times[1:])):
        raise ValueError('Prediction timestamps must be nondecreasing')
    counts = dict.fromkeys(COUNTS, 0)
    errors = []
    for t, ref in reference:
        if ref > 0 and not low <= ref <= high:
            counts['excluded_outside_range'] += 1
            continue
        at = bisect.bisect_right(times, t) - 1
        pred = predictions[at][1] if at >= 0 else 0.
        voiced = ref > 0
        estimated = pred > 0
        counts['frames'] += 1
        counts['ref_voiced' if voiced else 'ref_unvoiced'] += 1
        counts['pred_voiced'] += estimated
        counts['true_voiced'] += voiced and estimated
        counts['false_voiced'] += not voiced and estimated
        if voiced and estimated:
            cents = 1200. * math.log2(pred / ref)
            error = abs(cents)
            errors.append(error)
            counts['correct20'] += error <= 20.
            counts['correct50'] += error <= 50.
            counts['correct_chroma50'] += abs(math.remainder(cents, 1200.)) <= 50.
            counts['gross200'] += error > 200.
            counts['octave_error'] += abs(round(cents / 1200.)) >= 1 and abs(math.remainder(cents, 1200.)) <= 50.
    return finish(counts, errors)


def self_test():
    reference = [(0., 440.), (.01, 0.), (.02, 220.)]
    exact = score(reference, reference)
    assert exact['rpa50'] == 1. and exact['voicing_false_alarm'] == 0.
    octave = score(reference, [(0., 880.), (.01, 0.), (.02, 440.)])
    assert octave['rpa50'] == 0. and octave['rca50'] == 1. and octave['octave_error'] == 2
    wrong_voice = score(reference, [(0., 0.), (.01, 440.), (.02, 0.)])
    assert wrong_voice['voicing_recall'] == 0. and wrong_voice['voicing_false_alarm'] == 1.
    delayed = score(reference, [(.001, 440.), (.011, 0.), (.021, 220.)])
    assert delayed['rpa50'] == 0. and delayed['voicing_false_alarm'] == 1.
    repeated = score([(.01, 220.)], [(0., 440.), (.01, 440.), (.01, 220.)])
    assert repeated['rpa50'] == 1.
    # Four sample indices [0,1,2,3] have centre 1.5, not 2.5. Verify the
    # versioned legacy correction without inspecting any corpus results.
    end, window, rate = 4, 4, 44100.
    legacy = (end - .5 * (window - 1)) / rate
    corrected = (end - .5 * (window + 1)) / rate
    assert abs(legacy - 1. / rate - corrected) < 1.e-15
    assert abs(corrected * rate - 1.5) < 1.e-12


def aggregate(rows):
    totals = {key: sum(row[key] for row in rows) for key in COUNTS}
    errors = [error for row in rows for error in row['_errors']]
    micro = finish(totals, errors)
    macro = {}
    for key in ('voicing_recall', 'voicing_false_alarm', 'voicing_precision', 'rpa20', 'rpa50',
                'rca50', 'pitch_accuracy50_when_both_voiced', 'gross_error200_when_both_voiced',
                'octave_error_when_both_voiced', 'median_abs_cents'):
        values = [row[key] for row in rows if row[key] is not None]
        macro[key] = statistics.fmean(values) if values else None
    return {'clips': len(rows), 'micro': micro, 'macro': macro}


def strip_private(obj):
    if isinstance(obj, dict): return {k: strip_private(v) for k, v in obj.items() if not k.startswith('_')}
    if isinstance(obj, list): return [strip_private(v) for v in obj]
    return obj


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--corpus', required=True, type=Path)
    p.add_argument('--traces', required=True, type=Path)
    p.add_argument('--out', required=True, type=Path)
    args = p.parse_args()
    self_test()
    manifest = list(csv.DictReader((args.traces / 'manifest.csv').open()))
    schemas = {row.get('center_schema') for row in manifest}
    schema_file = args.traces / 'timing-schema.json'
    if schemas == {'2'}:
        if schema_file.exists():
            declared = json.loads(schema_file.read_text())
            if declared.get('schema_version') != 2:
                raise ValueError('Conflicting timing schemas; refusing a double correction')
        center_schema, secondary_offset = 2, 0
    elif schemas == {None} and schema_file.exists():
        declared = json.loads(schema_file.read_text())
        if declared.get('schema_version') != 1 or declared.get('secondary_center_adjustment_samples') != -1:
            raise ValueError('Legacy timing requires an explicit schema1, minus-one-sample declaration')
        center_schema, secondary_offset = 1, -1
    else:
        raise ValueError('Unversioned or mixed timing schema; legacy traces require timing-schema.json')
    expected = {(f'vocadito_{i}', profile) for i in range(1, 41) for profile in ('Studio', 'Extreme', 'Ultra', 'Range')}
    present = {(row['clip'], row['profile']) for row in manifest}
    if len(present) != len(manifest): raise ValueError('Duplicate clip/profile entries in manifest')
    frames = []
    file_hashes = {}
    for record in manifest:
        clip, profile = record['clip'], record['profile']
        duration = int(record['input_frames']) / float(record['rate'])
        annotation = args.corpus / 'Annotations' / 'F0' / (clip + '_f0.csv')
        reference = [(float(t), float(hz)) for t, hz in csv.reader(annotation.open()) if float(t) <= duration]
        if any(not math.isfinite(t) or not math.isfinite(hz) or hz < 0 for t, hz in reference):
            raise ValueError('Invalid reference F0')
        trace_path = args.traces / (clip + '-' + profile + '.csv')
        trace = list(csv.DictReader(trace_path.open()))
        file_hashes[trace_path.name] = hashlib.sha256(trace_path.read_bytes()).hexdigest()
        if len(trace) != int(record['points']): raise ValueError('Trace length does not match manifest')
        if record['finite'] != '1': raise ValueError('Nonfinite render in manifest')
        basis = {'causal_as_of': 'end_seconds', 'nominal_window_center': 'nominal_center_seconds'}
        if profile == 'Extreme': basis['nominal_fast_window_center'] = 'nominal_fast_center_seconds'
        ranges = (90., 850.) if profile == 'Studio' else (128., 1100.) if profile == 'Ultra' else (70., 1100.)
        for name, column in basis.items():
            prediction = [(float(row[column]) + (secondary_offset / float(record['rate']) if name != 'causal_as_of' else 0.), float(row['frequency_hz']) if row['voiced'] == '1' else 0.) for row in trace]
            if any(not math.isfinite(t) or not math.isfinite(hz) or hz < 0 for t, hz in prediction):
                raise ValueError('Invalid prediction F0')
            for scope, (lo, hi) in {'all_reference': (0., math.inf), 'declared_pitch_range': ranges}.items():
                metrics = score(reference, prediction, lo, hi)
                metrics.update(clip=clip, profile=profile, time_basis=name, scope=scope,
                               sample_rate=float(record['rate']), duration_seconds=duration,
                               nominal_window_samples=int(record['full_window']),
                               nominal_fast_window_samples=int(record['fast_window']),
                               output_peak=float(record['output_peak']))
                frames.append(metrics)
    summary = []
    groups = sorted({(row['profile'], row['time_basis'], row['scope']) for row in frames})
    for profile, basis, scope in groups:
        rows = [row for row in frames if (row['profile'], row['time_basis'], row['scope']) == (profile, basis, scope)]
        summary.append(dict(profile=profile, time_basis=basis, scope=scope, **aggregate(rows)))
    result = {
        'raw_trace_center_schema': center_schema,
        'secondary_center_adjustment_samples': secondary_offset,
        'timestamp_correction': 'Schema1 raw nominal centre used end-(N-1)/2; subtract one source sample for end-(N+1)/2. Raw traces preserved. Schema2 is already corrected and receives no subtraction. Causal availability timestamps are unchanged.',
        'dataset': 'vocadito v3 DOI10.5281/zenodo.5578807; public annotated regression material, not an unseen or blinded holdout',
        'detector': 'actual Auto Pitch getDebugFrame() sampled every128source frames; neuralPitch=off; source-rate audio; fixed profile settings; Sound Source remains default Alto/Tenor(index4), Studio90..850Hz; Live profile ranges fixed in engine preparation',
        'method': 'score once per F0 annotation timestamp; latest prediction with time<=reference time; no interpolation across unvoiced gaps; no fitted lag; no exclusion of attacks, consonants or silence',
        'timing': 'causal_as_of includes window/acquisition/hysteresis delay. nominal_window_center subtracts predetermined analysiswindowhalf-length and hop clock. Extreme full/fast centre views are sensitivity observations because active tracker/onset-trim selection is not publicly exposed.',
        'metrics': 'RPA20/50 denominator=allreferencevoicedframes, including detector dropouts. RCA50 folds octaves. Gross error>200c reported conditionalonbothvoiced and perreferencevoiced. Voicing false alarm denominator=referenceunvoiced. Median/mean absolute cents are conditional on both reference and prediction being voiced. Macro is unweighted clip average.',
        'limitations': ['F0 labels describe actual sungpitch, not intended correctionnotes.', 'No perceptual/audio-quality or release-readiness score follows from these detector metrics.', 'No corpus tuning or best-lag search was performed.'],
        'scoring_self_test': 'PASS exact+octaveerror+voicingerror+causaldelay+duplicate-timestamp controls',
        'complete_40_clips_4_profiles': present == expected,
        'missing': sorted(expected - present),
        'summary': summary, 'per_clip': frames, 'trace_sha256': file_hashes,
    }
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(strip_private(result), indent=2) + '\n')
    for row in summary:
        if row['scope'] == 'all_reference':
            m = row['macro']; print(row['profile'], row['time_basis'], 'clips', row['clips'],
                'RPA50', round(m['rpa50'], 4), 'RPA20', round(m['rpa20'], 4),
                'VR', round(m['voicing_recall'], 4), 'VFA', round(m['voicing_false_alarm'], 4))

if __name__ == '__main__': main()
