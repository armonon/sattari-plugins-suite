#!/usr/bin/env python3
"""Run an immutable, preregistered performance matrix with per-job workload records."""
from pathlib import Path
import argparse
import datetime
import hashlib
import json
import subprocess
import sys
import time


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def workload():
    rows = subprocess.check_output(['ps', '-axo', 'pid,ppid,state,%cpu,command'], text=True).splitlines()
    return [row for row in rows if any(marker in row for marker in
            ('autopitch-recovery', 'autopitch-10', 'MainStage', 'AUHostingService'))]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', type=Path, required=True)
    parser.add_argument('--bundle', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--coordination-note', required=True,
                        help='State the actual workload coordination; this runner does not pause or stop other jobs')
    args = parser.parse_args()
    plan = json.loads(args.plan.read_text())
    output = args.out.resolve()
    if output.exists():
        parser.error('output must be a new directory')
    runner = Path(__file__).resolve().parent / 'run_performance_v13.py'
    binary = args.bundle.resolve() / 'Contents/MacOS/Sattari Auto Pitch'
    names = [job['name'] for job in plan['jobs']]
    if len(names) != len(set(names)) or any(Path(name).name != name for name in names):
        parser.error('plan job names must be unique simple filenames')
    for job in plan['jobs']:
        if not all(key in job for key in ('mode', 'seconds', 'rate', 'block')):
            parser.error('incomplete job: ' + job['name'])
    identity = {'plan_sha256': sha(args.plan), 'runner_sha256': sha(runner),
                'plugin_sha256_before': sha(binary),
                'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
                'coordination_note': args.coordination_note,
                'scope': 'Caller-thread CPU and wall timing in the direct AU harness; no DAW/device claim.',
                'completed': False, 'jobs': []}
    output.mkdir(parents=True)
    (output / 'plan.json').write_bytes(args.plan.read_bytes())
    record = output / 'summary.json'
    record.write_text(json.dumps(identity, indent=2) + '\n')
    for job in plan['jobs']:
        child_output = output / job['name']
        command = [sys.executable, str(runner), '--bundle', str(args.bundle.resolve()),
                   '--mode', job['mode'], '--seconds', str(job['seconds']),
                   '--rate', str(job['rate']), '--block', str(job['block']),
                   '--arch', 'arm64', '--qos', plan['qos'], '--out', str(child_output)]
        if 'profile' in job:
            command += ['--profile', str(job['profile'])]
        before = workload()
        started = time.monotonic()
        with (output / (job['name'] + '-runner.log')).open('w') as log:
            result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT)
        item = {'name': job['name'], 'command': command, 'runner_exit_code': result.returncode,
                'elapsed_seconds': time.monotonic() - started,
                'workload_before': before, 'workload_after': workload()}
        child_record = child_output / 'result.json'
        if child_record.is_file():
            measurement = json.loads(child_record.read_text())
            item.update(result_sha256=sha(child_record),
                        passed=measurement.get('passed', False),
                        cpu_budget_pass=measurement.get('cpu_budget_pass'),
                        wall_budget_pass=measurement.get('wall_budget_pass'))
        else:
            item['passed'] = False
        identity['jobs'].append(item)
        record.write_text(json.dumps(identity, indent=2) + '\n')
        print(json.dumps({key: item[key] for key in ('name', 'runner_exit_code', 'passed')}), flush=True)
    identity['completed'] = True
    identity['plugin_sha256_after'] = sha(binary)
    identity['passed'] = all(job['passed'] and job['runner_exit_code'] == 0 for job in identity['jobs']) \
        and identity['plugin_sha256_before'] == identity['plugin_sha256_after']
    identity['ended_utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    record.write_text(json.dumps(identity, indent=2) + '\n')
    print(json.dumps({'completed': True, 'passed': identity['passed'], 'out': str(output)}), flush=True)
    return 0 if identity['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
