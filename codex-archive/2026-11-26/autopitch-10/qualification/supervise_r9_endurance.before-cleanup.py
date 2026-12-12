#!/usr/bin/env python3
"""Record workload context around the unchanged, frozen two-hour v13 runner."""
from pathlib import Path
import datetime
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time

BASE = Path(__file__).resolve().parents[1]
QUAL = BASE / 'qualification'
SOURCE = BASE.parent / 'autopitch-recovery/source'
OUT = BASE / 'performance/r9-five-instance-endurance-v13'
COMMIT = 'b2fc838797c05e42b11cc6bf9c7c6e203228bba2'
MANIFEST = 'ef6d178a2a5481f1079182a5d8dbc0fc034f5259fac6971d9b157e9830a822b1'
NOHARM = '0cf6945f5596e22129c34b2308b9175966a683e3178d000f014ec7621a09db99'


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def sha(path):
    h = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


def command(*args):
    return subprocess.check_output(args, text=True).strip()


def identities(plan):
    assert command('git', '-C', str(SOURCE), 'rev-parse', 'HEAD') == COMMIT
    assert command('git', '-C', str(SOURCE), 'status', '--porcelain') == ''
    candidate = BASE / 'candidate-r9'
    assert sha(candidate / 'manifest.json') == MANIFEST
    manifest = json.loads((candidate / 'manifest.json').read_text())
    for entry in manifest['files']:
        assert sha(candidate / entry['path']) == entry['sha256'], entry['path']
    pins = {'run_sustained_v13.py': plan['runner_sha256'],
            'run_performance_v13.py': plan['performance_runner_sha256'],
            'au-performance-probe-v13': plan['harness_sha256']}
    for name, expected in pins.items():
        assert sha(QUAL / name) == expected, name
    return {'source_commit': COMMIT, 'source_clean': True,
            'candidate_manifest_sha256': MANIFEST, 'verified_package_files': len(manifest['files']),
            'harness_and_runner_pins': pins}


def main():
    plan = json.loads((BASE / 'performance/r9-endurance-plan.json').read_text())
    before = identities(plan)
    contracts = json.loads((QUAL / 'r9-contract-ledger.json').read_text())
    assert contracts['passed'] and contracts['total_jobs'] == 64
    gate_files = [QUAL / 'r9-contract-ledger.json']
    for arch in ('arm64', 'x86_64'):
        path = QUAL / ('r9-noharm-' + arch) / 'results.json'
        rows = json.loads(path.read_text())
        assert {r['name'] for r in rows} == {'noharm-%02d' % i for i in (*range(1, 8), *range(9, 13))}
        assert len(rows) == 11 and all(r['exit_code'] == 0 and r['executable_unchanged'] and r['executable_sha256'] == NOHARM and r['executable_sha256_after'] == NOHARM for r in rows)
        gate_files.append(path)
        wrapper = QUAL / ('r9-wrappers-' + arch) / 'summary.json'
        w = json.loads(wrapper.read_text())
        assert w['passed']
        gate_files.append(wrapper)
    assert not OUT.exists(), 'Fresh output required; never overwrite a failed run'
    assert shutil.disk_usage(BASE).free >= 2 * 1024**3, 'Insufficient output headroom'
    OUT.mkdir()
    record = {'started_utc': utc(), 'plan_sha256': sha(BASE / 'performance/r9-endurance-plan.json'),
              'supervisor_sha256': sha(Path(__file__)), 'before': before,
              'gate_sha256': {str(p.relative_to(BASE)): sha(p) for p in gate_files},
              'system': {'macos': command('/usr/bin/sw_vers'), 'hardware': command('/usr/sbin/sysctl', '-n', 'hw.model', 'hw.memsize', 'machdep.cpu.brand_string')},
              'scope': 'Five direct AU instances at48k/512 for7200s; ordinary OS/user background uncontrolled. Additional paired neural, browser and MainStage workload is recorded separately; this is not a quiet or physical-device endurance claim.',
              'completed': False}
    cmd = ['/usr/bin/caffeinate', '-i', sys.executable, str(QUAL / 'run_sustained_v13.py'),
           '--bundle', str(BASE / 'candidate-r9/bundles/AU/Sattari Auto Pitch.component'),
           '--out', str(OUT / 'run'), '--seconds', '7200']
    record['command'] = cmd
    (OUT / 'supervision.json').write_text(json.dumps(record, indent=2) + '\n')
    with (OUT / 'process-snapshots.jsonl').open('x') as inventory, (OUT / 'runner.log').open('x') as log:
        def snapshot(stage):
            value = {'utc': utc(), 'stage': stage,
                     'processes': command('/bin/ps', '-axo', 'pid,ppid,pcpu,rss,comm'),
                     'thermal_observation': subprocess.run(['/usr/bin/pmset', '-g', 'therm'], text=True, capture_output=True).stdout.strip(),
                     'free_disk_bytes': shutil.disk_usage(BASE).free}
            inventory.write(json.dumps(value) + '\n')
            inventory.flush()
        snapshot('before-launch')
        child = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT)
        record['coordinator_pid'] = child.pid
        (OUT / 'supervision.json').write_text(json.dumps(record, indent=2) + '\n')
        print(json.dumps({'status': 'started', 'utc': utc(), 'pid': child.pid, 'out': str(OUT)}), flush=True)
        next_sample = time.monotonic() + 60
        while child.poll() is None:
            if time.monotonic() >= next_sample:
                snapshot('during-run')
                print(json.dumps({'status': 'running', 'utc': utc()}), flush=True)
                next_sample += 60
            time.sleep(1)
        snapshot('after-exit')
    record.update(completed=True, completed_utc=utc(), coordinator_exit_code=child.returncode)
    try:
        record['after'] = identities(plan)
        record['identities_unchanged'] = record['before'] == record['after']
    except Exception as error:
        record['identities_unchanged'] = False
        record['postflight_error'] = repr(error)
    coordination = json.loads((OUT / 'run/coordination.json').read_text())
    record['coordination_sha256'] = sha(OUT / 'run/coordination.json')
    record['passed'] = child.returncode == 0 and record['identities_unchanged'] and coordination.get('passed') is True
    (OUT / 'supervision.json').write_text(json.dumps(record, indent=2) + '\n')
    print(json.dumps({'status': 'completed', 'passed': record['passed'], 'coordinator_exit_code': child.returncode, 'out': str(OUT)}), flush=True)
    return 0 if record['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
