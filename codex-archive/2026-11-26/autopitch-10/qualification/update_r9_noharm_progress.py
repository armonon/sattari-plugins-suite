#!/usr/bin/env python3
"""Read-only progress/postflight for the two frozen NoHarm runners; never retries."""
from pathlib import Path
import datetime
import hashlib
import json
import re

q = Path(__file__).resolve().parent
expected = '0cf6945f5596e22129c34b2308b9175966a683e3178d000f014ec7621a09db99'
selected = [1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12]
architectures = {}
for arch in ['arm64', 'x86_64']:
    folder = q / f'r9-noharm-{arch}'
    path = folder / 'results.json'
    rows = json.loads(path.read_text()) if path.exists() else []
    launch = json.loads((q / f'r9-noharm-{arch}-launch.json').read_text())
    complete = launch['status'] == 'complete'
    failures, completed, log_hashes, warnings = [], [], {}, []
    for row in rows:
        log = folder / (row['name'] + '.log')
        text = log.read_text()
        log_hashes[log.name] = hashlib.sha256(log.read_bytes()).hexdigest()
        good = (row['exit_code'] == 0 and row['executable_unchanged']
                and row['executable_sha256'] == row['executable_sha256_after'] == expected
                and 'NO-HARM MATRIX PASS: 0 failing check(s)' in text)
        (completed if good else failures).append(row['name'])
    for log in folder.glob('*.log'):
        for line in log.read_text(errors='replace').splitlines():
            if re.search(r'\bBAD\b', line) or line.startswith(('FAIL ', 'NO-HARM MATRIX FAIL')):
                warnings.append({'log': log.name, 'line': line})
    if complete and (len(rows) != 11 or launch['exit'] != 0
                     or not launch['executable_unchanged'] or not launch['runner_unchanged']):
        failures.append('runner/postflight')
    architectures[arch] = {
        'complete': complete, 'completed': len(rows), 'passed_completed': len(completed),
        'failed_completed': failures, 'raw_failure_lines': warnings,
        'completed_sections': completed, 'runner_exit_code': launch.get('exit'),
        'elapsed_sections_seconds': sum(row['elapsed_seconds'] for row in rows),
        'records': str(path), 'logs_sha256': log_hashes,
    }
result = {
    'updated_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
    'source_commit': 'b2fc838797c05e42b11cc6bf9c7c6e203228bba2',
    'executable_sha256': expected, 'selected_checks': selected,
    'scope': ['Functional regressions concurrent with other qualification; no quiet timing claim.',
              'NoHarm08 120-audio-minute run is held and not covered by this summary.',
              'Check12 after-warmup C++new audit is separate from full allocator qualification.'],
    'architectures': architectures,
    'complete': all(row['complete'] for row in architectures.values()),
}
result['passed'] = result['complete'] and all(
    row['passed_completed'] == 11 and not row['failed_completed'] and not row['raw_failure_lines']
    for row in architectures.values())
(q / 'r9-noharm-summary.json').write_text(json.dumps(result, indent=2) + '\n')
print(json.dumps({arch: {k: v for k, v in row.items() if k not in ['records', 'logs_sha256']}
                  for arch, row in architectures.items()}, indent=2))
raise SystemExit(1 if any(row['failed_completed'] or row['raw_failure_lines']
                         for row in architectures.values()) else 0)
