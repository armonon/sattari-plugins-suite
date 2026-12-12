#!/usr/bin/env python3
"""Record workload context around the unchanged, frozen two-hour v13 runner."""
from pathlib import Path
import datetime
import hashlib
import json
import os
import signal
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
    assert plan['source_commit'] == COMMIT and plan['candidate_manifest_sha256'] == MANIFEST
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


class SupervisorInterrupted(BaseException):
    def __init__(self, signum):
        self.signum = signum
        super().__init__('Interrupted by signal ' + str(signum))


def save_record(record, output):
    temporary = output / 'supervision.tmp'
    temporary.write_text(json.dumps(record, indent=2) + '\n')
    temporary.replace(output / 'supervision.json')


def owned_host_groups(coordinator_pid):
    # The frozen coordinator creates its two direct children as new sessions.
    # Restrict emergency cleanup to those current, directly owned group leaders.
    groups = []
    for line in command('/bin/ps', '-axo', 'pid=,ppid=,pgid=').splitlines():
        pid, parent, group = map(int, line.split())
        if parent == coordinator_pid and pid == group:
            groups.append(group)
    return groups


def monitor(cmd, record, output, log, snapshot, caffeinate='/usr/bin/caffeinate', sample_seconds=60):
    """Own the coordinator lifetime; its SIGINT finally owns the host groups."""
    child = awake = None
    previous = {sig: signal.getsignal(sig) for sig in (signal.SIGINT, signal.SIGTERM)}

    def interrupted(signum, _frame):
        raise SupervisorInterrupted(signum)

    for sig in previous:
        signal.signal(sig, interrupted)
    try:
        snapshot('before-launch')
        # A separate session prevents terminal signals from bypassing our
        # coordinator-first cleanup; it starts its own two host sessions.
        child = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
        record['coordinator_pid'] = child.pid
        awake_cmd = [caffeinate, '-i', '-w', str(child.pid)]
        record['caffeinate_command'] = awake_cmd
        awake = subprocess.Popen(awake_cmd, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
        record['caffeinate_pid'] = awake.pid
        save_record(record, output)
        print(json.dumps({'status': 'started', 'utc': utc(), 'pid': child.pid, 'out': str(output)}), flush=True)
        next_sample = time.monotonic() + sample_seconds
        while child.poll() is None:
            if awake.poll() is not None and child.poll() is None:
                raise RuntimeError('caffeinate exited while coordinator was still running')
            if time.monotonic() >= next_sample:
                snapshot('during-run')
                print(json.dumps({'status': 'running', 'utc': utc()}), flush=True)
                next_sample += sample_seconds
            time.sleep(min(1, sample_seconds))
    except BaseException as error:
        record['supervision_error'] = repr(error)
        if isinstance(error, SupervisorInterrupted):
            record['interrupted_signal'] = error.signum
        elif isinstance(error, KeyboardInterrupt):
            record['interrupted_signal'] = signal.SIGINT
    finally:
        # Repeated signals must not interrupt the coordinator's two bounded
        # host-group cleanup waits or the final failure record.
        for sig in previous:
            signal.signal(sig, signal.SIG_IGN)
        try:
            if child is not None and child.poll() is None:
                record['cleanup_requested'] = 'SIGINT to direct coordinator'
                child.send_signal(signal.SIGINT)
                try:
                    child.wait(timeout=35)
                except subprocess.TimeoutExpired:
                    record['cleanup_error'] = 'Coordinator exceeded35s graceful cleanup; forced termination required'
                    try:
                        groups = owned_host_groups(child.pid)
                    except Exception as error:
                        groups = []
                        record['host_group_discovery_error'] = repr(error)
                    record['forced_host_groups'] = groups
                    for group in groups:
                        try:
                            os.killpg(group, signal.SIGTERM)
                        except ProcessLookupError:
                            pass
                    child.terminate()
                    try:
                        child.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        child.kill()
                        child.wait()
                    for group in groups:
                        try:
                            os.killpg(group, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
        except BaseException as error:
            record['cleanup_error'] = repr(error)
        record['coordinator_exit_code'] = child.returncode if child is not None else None
        try:
            if awake is not None:
                try:
                    awake.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    awake.terminate()
                    try:
                        awake.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        awake.kill()
                        awake.wait()
                record['caffeinate_exit_code'] = awake.returncode
        except BaseException as error:
            record['caffeinate_cleanup_error'] = repr(error)
        try:
            snapshot('after-exit')
        except BaseException as error:
            record['snapshot_error'] = repr(error)
        # The caller finalizes while signals are ignored, then restores these.
    return previous


def finalize(record, plan, output):
    record.update(completed=True, completed_utc=utc())
    try:
        record['after'] = identities(plan)
        record['identities_unchanged'] = record['before'] == record['after']
    except BaseException as error:
        record['identities_unchanged'] = False
        record['postflight_error'] = repr(error)
    coordination = {}
    try:
        path = output / 'run/coordination.json'
        coordination = json.loads(path.read_text())
        assert isinstance(coordination, dict), 'coordination must be an object'
        record['coordination_sha256'] = sha(path)
    except BaseException as error:
        record['coordination_error'] = repr(error)
        coordination = {}
    errors = any(key in record for key in ('supervision_error', 'cleanup_error', 'caffeinate_cleanup_error', 'snapshot_error', 'coordination_error'))
    record['run_completed'] = coordination.get('completed') is True
    record['passed'] = not errors and record.get('coordinator_exit_code') == 0 and record['identities_unchanged'] and coordination.get('passed') is True
    record['status'] = 'interrupted' if 'interrupted_signal' in record else 'completed' if record['passed'] else 'failed'
    save_record(record, output)
    if 'interrupted_signal' in record:
        return 128 + record['interrupted_signal']
    return 0 if record['passed'] else 1


def main():
    plan = json.loads((BASE / 'performance/r9-endurance-plan.json').read_text())
    before = identities(plan)
    contracts = json.loads((QUAL / 'r9-contract-ledger.json').read_text())
    assert contracts['passed'] and contracts['total_jobs'] == 64 and contracts['source_commit'] == COMMIT
    postflight_path = QUAL / 'r9-contract-postflight.json'
    assert contracts['postflight_path'] == str(postflight_path)
    assert sha(postflight_path) == contracts['postflight_sha256']
    postflight = json.loads(postflight_path.read_text())
    assert postflight['passed'] and postflight['total_jobs'] == 64
    assert postflight['source_commit'] == COMMIT and postflight['package_manifest_sha256'] == MANIFEST
    gate_files = [QUAL / 'r9-contract-ledger.json', postflight_path]
    for arch in ('arm64', 'x86_64'):
        path = QUAL / ('r9-noharm-' + arch) / 'results.json'
        rows = json.loads(path.read_text())
        assert {r['name'] for r in rows} == {'noharm-%02d' % i for i in (*range(1, 8), *range(9, 13))}
        assert len(rows) == 11 and all(r['exit_code'] == 0 and r['executable_unchanged'] and r['executable_sha256'] == NOHARM and r['executable_sha256_after'] == NOHARM for r in rows)
        gate_files.append(path)
        wrapper = QUAL / ('r9-wrappers-' + arch) / 'summary.json'
        w = json.loads(wrapper.read_text())
        assert w['passed'] and w['complete'] and w['source_commit'] == COMMIT
        assert w['architecture'] == arch and w['manifest_sha256'] == MANIFEST and w['candidate_manifest_unchanged']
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
    cmd = [sys.executable, str(QUAL / 'run_sustained_v13.py'),
           '--bundle', str(BASE / 'candidate-r9/bundles/AU/Sattari Auto Pitch.component'),
           '--out', str(OUT / 'run'), '--seconds', '7200']
    record['command'] = cmd
    save_record(record, OUT)
    previous = {}
    with (OUT / 'process-snapshots.jsonl').open('x') as inventory, (OUT / 'runner.log').open('x') as log:
        def snapshot(stage):
            value = {'utc': utc(), 'stage': stage,
                     'processes': command('/bin/ps', '-axo', 'pid,ppid,pcpu,rss,comm'),
                     'thermal_observation': subprocess.run(['/usr/bin/pmset', '-g', 'therm'], text=True, capture_output=True).stdout.strip(),
                     'free_disk_bytes': shutil.disk_usage(BASE).free}
            inventory.write(json.dumps(value) + '\n')
            inventory.flush()
        previous = monitor(cmd, record, OUT, log, snapshot)
    try:
        result = finalize(record, plan, OUT)
        print(json.dumps({'status': record['status'], 'passed': record['passed'], 'coordinator_exit_code': record['coordinator_exit_code'], 'out': str(OUT)}), flush=True)
        return result
    finally:
        for sig, handler in previous.items():
            signal.signal(sig, handler)


if __name__ == '__main__':
    raise SystemExit(main())
