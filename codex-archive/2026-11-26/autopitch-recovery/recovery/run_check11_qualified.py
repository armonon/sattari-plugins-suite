#!/usr/bin/env python3
"""Run the fixed strict timing gate, preserving command, hashes and full output."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time

p = argparse.ArgumentParser()
p.add_argument('--label', required=True)
p.add_argument('--arch', choices=['arm64', 'x86_64'], required=True)
p.add_argument('--rate', type=int)
p.add_argument('--quick', action='store_true')
p.add_argument('--commit', required=True)
a = p.parse_args()
root = Path(__file__).resolve().parent.parent
binary = root / 'build/AutoPitchNoHarm'
log = root / 'recovery' / (a.label + '.log')
metadata = log.with_suffix('.json')
if log.exists() or metadata.exists():
    raise SystemExit('Evidence label already exists; choose a new label')
env = os.environ.copy()
for key in ['NOHARM_XPOSE_SR', 'NOHARM_XPOSE_QUICK', 'NOHARM_XPOSE_SEMIS']:
    env.pop(key, None)
overrides = {}
if a.rate:
    overrides['NOHARM_XPOSE_SR'] = str(a.rate)
if a.quick:
    overrides['NOHARM_XPOSE_QUICK'] = '1'
env.update(overrides)
command = ['/usr/bin/arch', '-' + a.arch, str(binary), '--check', '11']
sha = hashlib.sha256(binary.read_bytes()).hexdigest()
start = datetime.datetime.now(datetime.timezone.utc).isoformat()
t0 = time.monotonic()
with log.open('w') as output:
    result = subprocess.run(command, env=env, stdout=output, stderr=subprocess.STDOUT)
after = hashlib.sha256(binary.read_bytes()).hexdigest()
data = dict(command=command, environment_overrides=overrides, source_commit=a.commit,
            start_utc=start, elapsed_seconds=time.monotonic()-t0, exit_code=result.returncode,
            binary_sha256_before=sha, binary_sha256_after=after,
            binary_unchanged=sha == after, log=str(log))
metadata.write_text(json.dumps(data, indent=2) + '\n')
print(json.dumps(data), flush=True)
raise SystemExit(result.returncode if sha == after else 3)
