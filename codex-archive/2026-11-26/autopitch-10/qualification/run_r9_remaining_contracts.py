#!/usr/bin/env python3
"""Run the released R9 remaining native/Rosetta groups with frozen identity checks."""
from pathlib import Path
import datetime
import hashlib
import json
import subprocess
import time

HERE = Path(__file__).resolve().parent
BASE = HERE.parent
REPO = BASE.parent / 'autopitch-recovery/source'
BUILD = BASE.parent / 'autopitch-recovery/build'


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def save_new(path, record):
    with path.open('x') as stream:
        stream.write(json.dumps(record, indent=2) + '\n')


def verify(pre):
    git = lambda *args: subprocess.check_output(['git', '-C', str(REPO), *args], text=True).strip()
    checks = {
        'source_commit': git('rev-parse', 'HEAD') == pre['source_commit'],
        'source_clean': not git('status', '--porcelain'),
        'qualifier': sha(REPO / 'scripts/qualify_autopitch_recovery.py') == pre['qualifier_sha256'],
        'build_provenance': sha(BASE / 'build-r9-provenance.json') == pre['build_provenance_sha256'],
        'handoff': sha(BASE / 'candidate-r9-handoff.json') == pre['handoff_sha256'],
        'package_manifest': sha(BASE / 'candidate-r9/manifest.json') == pre['package_manifest_sha256'],
        'package_members': all(sha(BASE / 'candidate-r9' / p) == h for p, h in pre['package_files'].items()),
        'all_build_files': all(sha(BUILD / p) == h for p, h in pre['build_files'].items()),
    }
    return {'utc': utc(), 'checks': checks, 'passed': all(checks.values())}


def main():
    pre = json.loads((HERE / 'r9-contract-preflight.json').read_text())
    plan = json.loads((HERE / 'r9-frozen-source-qualification-plan.json').read_text())
    assert json.loads((HERE / 'r9-native-focused-checkpoint.json').read_text())['passed']
    vocal = json.loads((BASE / 'vocal-run-provenance-r9.json').read_text())
    assert vocal['status'] == 'completed' and vocal['postflight_passed']
    for label, expected in [('native_remaining', 21), ('rosetta', 31)]:
        command = plan['commands'][label]
        output = Path(command[command.index('--out') + 1])
        assert not output.exists()
        selected = set(command[command.index('--select') + 1].split(','))
        assert len(selected) == expected and 'popup-controls' not in selected
        before = verify(pre)
        assert before['passed'], before
        save_new(HERE / ('r9-' + label + '-preflight.json'), before)
        print('PHASE START ' + label, flush=True)
        start = time.monotonic()
        result = subprocess.run(command)
        after = verify(pre)
        records = json.loads((output / 'results.json').read_text())
        passed = (result.returncode == 0 and after['passed'] and len(records) == expected
                  and {row['name'] for row in records} == selected
                  and all(row['exit_code'] == 0 and row['executable_unchanged'] for row in records))
        record = {'phase': label, 'command': command, 'exit_code': result.returncode,
                  'elapsed_seconds': time.monotonic() - start, 'preflight': before, 'postflight': after,
                  'expected_jobs': expected, 'jobs': records, 'passed': passed,
                  'raw_files': {str(p): sha(p) for p in sorted(output.iterdir()) if p.is_file()},
                  'scope': 'Contended functional correctness. Native focused10 and Live-owned popup are aggregated separately.'}
        save_new(HERE / ('r9-' + label + '-checkpoint.json'), record)
        print('PHASE ' + ('PASS ' if passed else 'FAIL ') + label + ' jobs=' + str(len(records)), flush=True)
        if not passed:
            return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
