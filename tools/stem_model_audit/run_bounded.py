#!/usr/bin/env python3
"""Run one isolated graph probe; record evidence and stop on resource pressure."""
import argparse
import datetime
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import shutil
import signal
import subprocess
import time

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--label', required=True)
p.add_argument('--artifact', type=Path, required=True, help='Original graph/archive for identity hashing')
p.add_argument('--output', type=Path, required=True)
p.add_argument('--seconds', type=float, default=75)
p.add_argument('--rss-mib', type=float, default=1536)
p.add_argument('--scope', help='Override measurement scope for a real audio pipeline probe.')
p.add_argument('command', nargs=argparse.REMAINDER)
a = p.parse_args()
if a.command and a.command[0] == '--':
    a.command = a.command[1:]
if not a.command or not a.artifact.is_file():
    p.error('A command and an existing artifact are required.')
if any(not math.isfinite(x) or x <= 0 for x in (a.seconds, a.rss_mib)):
    p.error('Limits must be positive finite numbers.')
a.output.parent.mkdir(parents=True, exist_ok=True)

def sysctl(name):
    result = subprocess.run(['sysctl', '-n', name], capture_output=True, text=True, timeout=3)
    return result.stdout.strip() if result.returncode == 0 else None

sha = hashlib.sha256()
with a.artifact.open('rb') as f:
    for block in iter(lambda: f.read(1024 * 1024), b''):
        sha.update(block)
report = {
    'schema': 'StemDeck.graph-audit.v1', 'label': a.label,
    'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
    'artifact': {'name': a.artifact.name, 'bytes': a.artifact.stat().st_size, 'sha256': sha.hexdigest()},
    'command': a.command, 'hardware': {'os': platform.platform(),
        'cpu': sysctl('machdep.cpu.brand_string'), 'ram_bytes': sysctl('hw.memsize')},
    'swap_before': sysctl('vm.swapusage'), 'free_bytes_before': shutil.disk_usage(a.output.parent).free,
    'limits': {'wall_seconds': a.seconds, 'sampled_child_rss_mib': a.rss_mib},
    'scope': a.scope or ('Synthetic spectral tensors, isolated graph; no music quality or device audio claim. '
             'Process/session cold, OS caches uncontrolled. RSS sampled at ~250ms, soft guard, '
             'excludes separate GPU/CoreML services. Inference timings exclude output validation.'),
}
if report['free_bytes_before'] < 512 * 1024**2:
    p.error('Less than 512MiB free; refusing to launch.')
log = a.output.with_suffix('.jsonl')
errors = a.output.with_suffix('.stderr.txt')
started = time.monotonic()
peak = 0
guard = None
interruption_requested = False
def interrupted(signum, frame):
    global interruption_requested
    interruption_requested = True

signal.signal(signal.SIGINT, interrupted)
signal.signal(signal.SIGTERM, interrupted)
signal.signal(signal.SIGHUP, interrupted)
with log.open('w') as out, errors.open('w') as err:
    child = None
    result = None
    try:
        child = subprocess.Popen(a.command, stdout=out, stderr=err)
        while child.poll() is None:
            ps = subprocess.run(['ps', '-o', 'rss=', '-p', str(child.pid)], capture_output=True,
                                text=True, timeout=2)
            if ps.returncode == 0 and ps.stdout.strip().isdigit():
                peak = max(peak, int(ps.stdout.strip()) * 1024)
            elif child.poll() is None:
                raise RuntimeError('Cannot sample child process RSS.')
            if interruption_requested:
                guard = 'interrupted'
            elif time.monotonic() - started >= a.seconds:
                guard = 'wall_limit'
            elif peak > a.rss_mib * 1024**2:
                guard = 'rss_limit'
            elif shutil.disk_usage(a.output.parent).free < 512 * 1024**2:
                guard = 'disk_free_below_512mib'
            if guard:
                break
            time.sleep(.25)
    except KeyboardInterrupt:
        guard = 'interrupted'
    except Exception as error:
        guard = 'monitor_failed'
        report['monitor_error'] = str(error)
    finally:
        if child is not None and child.poll() is None:
            child.terminate()
            try:
                child.wait(timeout=3)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()
        if child is not None:
            result = child.wait()
        if interruption_requested:
            guard = 'interrupted'
events = []
for line in log.read_text().splitlines():
    # CoreML/BNNS can write a diagnostic without a trailing newline before an
    # event. Keep the raw log and recover only a complete JSON event object.
    for offset, character in enumerate(line):
        if character != '{':
            continue
        try:
            event = json.loads(line[offset:])
        except json.JSONDecodeError:
            continue
        if isinstance(event, dict) and isinstance(event.get('event'), str):
            events.append(event)
            break
report.update(exit_code=result, guard=guard, wall_seconds=time.monotonic() - started,
              sampled_peak_child_rss_bytes=peak, events=events,
              swap_after=sysctl('vm.swapusage'), free_bytes_after=shutil.disk_usage(a.output.parent).free)
report['complete'] = guard is None and result == 0 and any(e.get('event') == 'complete' for e in events)
a.output.write_text(json.dumps(report, indent=2) + '\n')
print(json.dumps({'label': a.label, 'complete': report['complete'], 'guard': guard,
                  'wall_seconds': report['wall_seconds'], 'sampled_peak_rss_mib': peak / 1024**2,
                  'report': str(a.output)}))
raise SystemExit(0 if report['complete'] else 1)
