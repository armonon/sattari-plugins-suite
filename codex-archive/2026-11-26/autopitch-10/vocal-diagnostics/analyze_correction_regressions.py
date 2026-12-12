"""Post-result diagnosis: octave-invariant chromatic correction versus absolute F0."""
from pathlib import Path
import bisect, csv, json, math, statistics

BASE = Path(__file__).resolve().parent.parent
CASES = [(34, 'Studio'), (29, 'Studio'), (20, 'Extreme'), (20, 'Ultra'), (34, 'Range')]
def midi(hz): return 69. + 12. * math.log2(hz / 440.)
def nearest(m): return math.floor(m + .5)
def describe(values):
    if not values: return {'count': 0}
    values = sorted(values)
    return {'count': len(values), 'median': statistics.median(values),
            'p95': values[max(0, math.ceil(.95 * len(values)) - 1)], 'maximum': values[-1]}
def metrics_document(revision):
    return json.loads((BASE / ('vocal-metrics.json' if revision == 5 else 'vocal-metrics-r6.json')).read_text())

def main():
    metrics = {r: metrics_document(r) for r in [5, 6]}
    results = []
    for clip, profile in CASES:
        raw = {}
        for revision, folder in [(5, 'vocal-traces'), (6, 'vocal-traces-r6')]:
            raw[revision] = [{k: float(v) for k, v in row.items()} for row in csv.DictReader((BASE / folder / f'vocadito_{clip}-{profile}.csv').open())]
        reference = [(float(t), float(hz)) for t, hz in csv.reader((BASE / f'corpus/Annotations/F0/vocadito_{clip}_f0.csv').open())]
        for basis, column in [('causal_as_of', 'end_seconds'), ('nominal_window_center', 'nominal_center_seconds')]:
            # Exact scorer naming is read from the frozen metric documents.
            rows = {}
            for revision in [5, 6]:
                matching = [r for r in metrics[revision]['per_clip'] if r['clip'] == f'vocadito_{clip}' and r['profile'] == profile and r['scope'] == 'all_reference' and (r['time_basis'] == 'causal_as_of' if basis == 'causal_as_of' else r['time_basis'] not in ['causal_as_of', 'nominal_fast_window_center'])]
                # The full-window view is the first noncausal view; fast is explicitly excluded below.
                if basis != 'causal_as_of': matching = [r for r in matching if 'fast' not in r['time_basis']]
                assert len(matching) == 1, [(r['time_basis']) for r in matching]
                rows[revision] = matching[0]
            duration = rows[6]['duration_seconds']
            times = {revision: [r[column] - (1. / 44100. if revision == 5 and basis != 'causal_as_of' else 0.) for r in raw[revision]] for revision in [5, 6]}
            subsets = {k: [] for k in ['all_paired_voiced', 'new_rpa50_losses', 'new_rpa50_losses_octave', 'new_rpa50_losses_pitch_class', 'octave_separated_predictions']}
            loss_counts = {'new_rpa50_losses': 0, 'octave_or_integer_octave_error_within_50c': 0, 'pitch_class_error_above_50c': 0, 'new_unvoiced': 0}
            per_version = {r: {'target_minus_detected': [], 'nearest_chromatic_residual': [], 'target_minus_nearest': [], 'applied_cents': [], 'applied_minus_nearest_residual': []} for r in [5, 6]}
            for time, true_hz in reference:
                if time > duration or true_hz <= 0: continue
                chosen = {}
                for revision in [5, 6]:
                    at = bisect.bisect_right(times[revision], time) - 1
                    chosen[revision] = raw[revision][at] if at >= 0 else None
                errors = {r: abs(1200. * math.log2(chosen[r]['frequency_hz'] / true_hz)) if chosen[r] and chosen[r]['voiced'] and chosen[r]['frequency_hz'] > 0 else math.inf for r in [5, 6]}
                lost = errors[5] <= 50. and errors[6] > 50.
                if lost:
                    loss_counts['new_rpa50_losses'] += 1
                    if not math.isfinite(errors[6]): loss_counts['new_unvoiced'] += 1
                if not all(math.isfinite(errors[r]) for r in [5, 6]): continue
                a, b = chosen[5], chosen[6]
                am, bm = midi(a['frequency_hz']), midi(b['frequency_hz'])
                ar, br = 100. * (a['target_midi'] - am), 100. * (b['target_midi'] - bm)
                an, bn = 100. * (nearest(am) - am), 100. * (nearest(bm) - bm)
                entry = {'applied_delta_abs': abs(b['applied_cents'] - a['applied_cents']),
                         'target_relative_detected_delta_abs': abs(br - ar),
                         'nearest_chromatic_residual_delta_abs': abs(bn - an),
                         'target_pitch_class_changed': abs(math.remainder(b['target_midi'] - a['target_midi'], 12.)) > 1.e-6,
                         'detected_octave_separated': abs(round((bm - am) / 12.)) >= 1 and abs(math.remainder(100. * (bm - am), 1200.)) <= 50.}
                subsets['all_paired_voiced'].append(entry)
                if entry['detected_octave_separated']: subsets['octave_separated_predictions'].append(entry)
                if lost:
                    chroma_error = abs(math.remainder(1200. * math.log2(b['frequency_hz'] / true_hz), 1200.))
                    group = 'octave' if chroma_error <= 50. else 'pitch_class'
                    loss_counts['octave_or_integer_octave_error_within_50c' if group == 'octave' else 'pitch_class_error_above_50c'] += 1
                    subsets['new_rpa50_losses'].append(entry)
                    subsets['new_rpa50_losses_' + group].append(entry)
                for revision, row, dm, residual, nearest_residual in [(5, a, am, ar, an), (6, b, bm, br, bn)]:
                    values = per_version[revision]
                    values['target_minus_detected'].append(abs(residual))
                    values['nearest_chromatic_residual'].append(abs(nearest_residual))
                    values['target_minus_nearest'].append(abs(100. * (row['target_midi'] - nearest(dm))))
                    values['applied_cents'].append(abs(row['applied_cents']))
                    values['applied_minus_nearest_residual'].append(abs(row['applied_cents'] - nearest_residual))
            subset_results = {}
            for name, values in subsets.items():
                subset_results[name] = {'frames': len(values), **{field: describe([v[field] for v in values]) for field in ['applied_delta_abs', 'target_relative_detected_delta_abs', 'nearest_chromatic_residual_delta_abs']},
                                        'target_pitch_class_changed_frames': sum(v['target_pitch_class_changed'] for v in values),
                                        'applied_delta_gt20c_frames': sum(v['applied_delta_abs'] > 20 for v in values),
                                        'applied_delta_gt50c_frames': sum(v['applied_delta_abs'] > 50 for v in values)}
            results.append({'clip': clip, 'profile': profile, 'time_basis': basis,
                            'metrics': {str(r): {k: rows[r][k] for k in ['ref_voiced', 'true_voiced', 'rpa50', 'rca50', 'correct50', 'correct_chroma50', 'octave_error', 'gross200']} for r in [5, 6]},
                            'new_regression_classification': loss_counts, 'paired_correction_subsets': subset_results,
                            'paired_voiced_absolute_control_values_cents': {str(r): {k: describe(v) for k, v in values.items()} for r, values in per_version.items()}})
    result = {'scope': 'Post-result read-only diagnosis of five requested R5/R6 per-clip declines; no retuning or audio perceptual inference.',
              'settings': 'Original evaluator sets legacy scale2 (Chromatic), keyRoot0, amount1, speed0.7, humanize0, neural off, default Natural style. Raw target and fed-ratio telemetry includes target holding and smoothing.',
              'definitions': ['RPA50 includes absolute octave correctness; RCA50 removes integer octaves.', 'Target-relative-detected residual is100*(target_midi-detected_midi); nearest chromatic residual is100*(round(detected_midi)-detected_midi).', 'Applied cents is1200*log2(the published ratio actually fed to the shifter), not a measurement of output F0.', 'Correction comparisons are R5/R6 changes at identical causal or fixed nominal-centre annotation times; they are not correction ground-truth scores.'],
              'limitations': ['Exact octave shifts can preserve chromatic correction ratios while changing absolute MIDI/UI/epoch-related behavior.', 'Near-octave errors, changed hysteresis targets, and smoothing can still change the fed correction.', 'Nominal-centre lookup associates controls with a detector window only; it does not align processed output audio.', 'F0 annotations describe sung pitch, not intended correction. Listening and output analysis are still required.'],
              'cases': results}
    (BASE / 'vocal-diagnostics/correction-regressions-r5-r6.json').write_text(json.dumps(result, indent=2) + '\n')
    for r in results:
        a, b = r['metrics']['5'], r['metrics']['6']
        print(r['clip'], r['profile'], r['time_basis'], 'RPA', round(100*a['rpa50'],2), round(100*b['rpa50'],2), 'RCA', round(100*a['rca50'],2), round(100*b['rca50'],2), 'losses', r['new_regression_classification'])

if __name__ == '__main__': main()
