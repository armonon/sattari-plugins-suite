import pathlib, subprocess, json, statistics, hashlib, datetime

p = pathlib.Path(__file__).resolve().parent
records = []
hashes = {kind: hashlib.sha256((p / ('preparation-' + kind)).read_bytes()).hexdigest() for kind in ['original', 'patched']}
for trial in range(5):
    for rate in [44100, 48000, 96000]:
        for kind in (['original', 'patched'] if trial % 2 == 0 else ['patched', 'original']):
            process = subprocess.run([str(p / ('preparation-' + kind)), str(rate)], text=True, capture_output=True, check=True)
            output = process.stdout
            (p / 'preparation-raw.log').open('a').write(f'{kind} trial={trial} {output}')
            values = dict(item.split('=', 1) for item in output.strip().split())
            row = {k: float(v) for k, v in values.items()}
            row.update(kind=kind, trial=trial)
            row['resident_prepare_delta'] = row['resident_prepared'] - row['resident_constructed']
            row['footprint_prepare_delta'] = row['footprint_prepared'] - row['footprint_constructed']
            records.append(row)
summaries = []
for rate in [44100, 48000, 96000]:
    result = {'rate': rate}
    for kind in ['original', 'patched']:
        rows = [r for r in records if r['rate'] == rate and r['kind'] == kind]
        result[kind] = {k: {'median': statistics.median(r[k] for r in rows), 'min': min(r[k] for r in rows), 'max': max(r[k] for r in rows)} for k in ['prepare_ms', 'resident_prepare_delta', 'footprint_prepare_delta', 'resident_prepared', 'footprint_prepared']}
    summaries.append(result)
result = {'created_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(), 'method': 'Actual frozen R6 stereo processor, 128-sample prepareToPlay, fresh process per trial; five trials per rate/candidate with alternating order. GUI initialized and constructor excluded from preparation delta. Native arm64. Patched binary substitutes only scratch capacity/pre-touch BQ changes in an otherwise frozen R6 RubberBand translation unit. This is a contended preparation diagnostic, not realtime callback or quiet timing qualification.', 'binaries_sha256': hashes, 'binary_hashes_unchanged': all(hashlib.sha256((p / ('preparation-' + k)).read_bytes()).hexdigest() == v for k, v in hashes.items()), 'summary': summaries, 'raw': records}
(p / 'preparation-results.json').write_text(json.dumps(result, indent=2) + '\n')
print(json.dumps(summaries, indent=2))
