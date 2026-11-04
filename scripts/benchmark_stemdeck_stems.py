#!/usr/bin/env python3
"""Bounded local timing probe. Synthetic audio is not a separation-quality test."""
import argparse
import datetime
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import shutil
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, default=ROOT / 'build/mobile-preview/StemDeckStemPerformanceProbe')
p.add_argument('--model', type=Path, default=ROOT / 'models/neural-model.onnx')
p.add_argument('--output', type=Path, required=True)
p.add_argument('--provider', choices=('cpu', 'mlprogram'), default='cpu')
p.add_argument('--passes', type=int, default=2)
p.add_argument('--frames', type=int, default=308224)
p.add_argument('--timeout', type=float, default=75)
p.add_argument('--max-rss-mib', type=float, default=2560)
a = p.parse_args()
if not a.binary.is_file() or not a.model.is_file():
    p.error('Build the diagnostic target and provide an existing local model.')
if (not 1 <= a.passes <= 8 or not 16 <= a.frames <= 44100 * 60
        or not math.isfinite(a.timeout) or a.timeout <= 0
        or not math.isfinite(a.max_rss_mib) or a.max_rss_mib <= 0):
    p.error('Invalid measurement bounds.')
a.output.parent.mkdir(parents=True, exist_ok=True)
log_path = a.output.with_suffix('.jsonl')
stderr_path = a.output.with_suffix('.stderr.txt')

def sysctl(name):
    r = subprocess.run(['sysctl', '-n', name], capture_output=True, text=True, check=False, timeout=5)
    return r.stdout.strip() if r.returncode == 0 else None

sha = hashlib.sha256()
with a.model.open('rb') as model:
    for chunk in iter(lambda: model.read(1024 * 1024), b''):
        sha.update(chunk)
report = {
    'schema': 'StemDeck.stem-performance.v1',
    'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
    'fixture': 'generated stereo; no musical separation quality claim',
    'cold_definition': 'new engine/session, not a cold OS/file cache or reboot',
    'memory_definition': 'sampled child RSS, 250ms polling; may miss peaks; excludes accelerator services; soft guard',
    'hardware': {'platform': platform.platform(), 'cpu': sysctl('machdep.cpu.brand_string'),
                 'memory_bytes': sysctl('hw.memsize'), 'swap_before': sysctl('vm.swapusage')},
    'model': {'file': a.model.name, 'bytes': a.model.stat().st_size, 'sha256': sha.hexdigest()},
    'configuration': {'provider_requested': a.provider, 'passes': a.passes,
                      'frames': a.frames, 'sample_rate': 44100,
                      'timeout_seconds': a.timeout, 'max_rss_mib': a.max_rss_mib},
    'free_bytes_before': shutil.disk_usage(a.output.parent).free,
    'events': [],
}
env = os.environ.copy()
env['SATTARI_STEMDECK_NEURAL_COREML'] = '0' if a.provider == 'cpu' else 'mlprogram'
started = time.monotonic()
peak_rss = 0
stop_reason = None
with log_path.open('w') as out, stderr_path.open('w') as err:
    process = subprocess.Popen([str(a.binary.resolve()), str(a.model.resolve()), str(a.passes), str(a.frames)],
                               env=env, stdout=out, stderr=err)
    try:
        while process.poll() is None:
            usage = subprocess.run(['ps', '-o', 'rss=', '-p', str(process.pid)],
                                   capture_output=True, text=True, timeout=2)
            if usage.returncode == 0 and usage.stdout.strip().isdigit():
                peak_rss = max(peak_rss, int(usage.stdout.strip()) * 1024)
            elif process.poll() is None:
                raise RuntimeError('Unable to sample child RSS; refusing an unmonitored run.')
            elapsed = time.monotonic() - started
            free_bytes = shutil.disk_usage(a.output.parent).free
            if elapsed >= a.timeout:
                stop_reason = 'wall_time_limit'
            elif peak_rss > a.max_rss_mib * 1024 * 1024:
                stop_reason = 'rss_limit'
            elif free_bytes < 128 * 1024 * 1024:
                stop_reason = 'host_free_space_below_128_mib'
            if stop_reason:
                break
            time.sleep(.25)
    except KeyboardInterrupt:
        stop_reason = 'interrupted'
    except Exception as error:
        stop_reason = 'monitor_failed'
        report['monitor_error'] = str(error)
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
    exit_code = process.wait()
report.update(exit_code=exit_code, stopped_by_guard=stop_reason,
              wall_seconds=time.monotonic() - started, sampled_peak_process_rss_bytes=peak_rss,
              free_bytes_after=shutil.disk_usage(a.output.parent).free,
              swap_after=sysctl('vm.swapusage'))
for line in log_path.read_text().splitlines():
    try:
        report['events'].append(json.loads(line))
    except json.JSONDecodeError:
        pass
report['complete'] = (stop_reason is None and exit_code == 0
                      and any(e.get('event') == 'complete' for e in report['events']))
a.output.write_text(json.dumps(report, indent=2) + '\n')
print(json.dumps({'report': str(a.output), 'complete': report['complete'], 'guard': stop_reason,
                  'wall_seconds': report['wall_seconds'], 'peak_rss_mib': peak_rss / 1024**2}))
raise SystemExit(0 if report['complete'] else 1)
