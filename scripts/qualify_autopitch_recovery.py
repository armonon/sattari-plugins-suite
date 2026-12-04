#!/usr/bin/env python3
"""Record commands, exact executable hashes, exit codes and raw qualification logs."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time

parser = argparse.ArgumentParser()
parser.add_argument('--build', type=Path, required=True)
parser.add_argument('--out', type=Path, required=True)
parser.add_argument('--arch', choices=['arm64', 'x86_64'], required=True)
parser.add_argument('--long', action='store_true')
parser.add_argument('--select', help='Comma-separated exact test names; default runs the complete list')
args = parser.parse_args()
args.out.mkdir(parents=True, exist_ok=False)
jobs = [
    ('yin-difference', 'AutoPitchYinDifferenceContract', []),
    ('live-yin', 'AutoPitchLiveYinContract', []),
    ('rubberband-polarity', 'AutoPitchRubberBandPolarityContract', []),
    ('linked-stereo', 'AutoPitchLiveLinkedStereoContract', []),
    ('extreme-wrap', 'AutoPitchExtremeWrapContinuityContract', []),
    ('fractional-grain', 'AutoPitchFractionalGrainContract', []),
    ('supported-pitch', 'AutoPitchSupportedPitchContract', []),
    ('neural-consumption', 'AutoPitchNeuralConsumptionContract', []),
    ('formant-controls', 'AutoPitchFormantControlsContract', []),
    ('popup-controls', 'AutoPitchPopupControlsContract', []),
    ('pitch-reacquisition', 'AutoPitchLivePitchReacquisitionContract', []),
    ('studio-reacquisition', 'AutoPitchStudioReacquisitionContract', []),
    ('nearest-enabled', 'AutoPitchNearestEnabledContract', []),
    ('transpose-analysis', 'AutoPitchTransposeAnalysisContract', []),
    ('phase-carry', 'AutoPitchResamplerPhaseContract', []),
    ('resampler-reset', 'AutoPitchResamplerContinuityContract', []),
    ('classifier-reset', 'AutoPitchClassifierResetContract', []),
    ('guidance-reset', 'AutoPitchRubberBandGuidanceResetContract', []),
    ('resampler-capacity', 'AutoPitchResamplerCapacityContract', []),
    ('rational-search', 'AutoPitchRationalSearchContract', []),
    ('source-alignment', 'AutoPitchRubberBandSourceAlignmentContract', []),
    ('allocations', 'AutoPitchAllocationContract', []),
    ('guided-stereo', 'AutoPitchLiveGuidedStereoContract', []),
    ('stereo-guidance', 'AutoPitchStereoGuidanceContract', []),
    ('state-recall', 'AutoPitchRecoveryStateContract', []),
    ('callback-schedule', 'AutoPitchCallbackScheduleContract', []),
    ('live-target-stereo', 'AutoPitchLiveTargetStereoContract', []),
    ('ara', 'AutoPitchARAContract', []),
    ('core', 'AutoPitchCoreContract', []),
    ('autokey-regression', 'AutoPitchCoreContract', ['--autokey-evidence']),
    ('source-match', 'AutoPitchCoreContract', ['--source-match-smoke']),
    ('clip', 'AutoPitchCoreContract', ['--clip-smoke']),
]
for check in list(range(1, 8)) + [9, 10, 11, 12]:
    jobs.append((f'noharm-{check:02}', 'AutoPitchNoHarm', ['--check', str(check)]))
if args.long:
    for rate in ['48000', '44100']:
        jobs.append((f'long-audio-{rate}', 'AutoPitchNoHarm', ['--check', '8', '--long-minutes', '120']))
if args.select:
    selected = set(args.select.split(','))
    unknown = selected - {j[0] for j in jobs}
    if unknown:
        raise SystemExit('Unknown checks: ' + ', '.join(sorted(unknown)))
    jobs = [j for j in jobs if j[0] in selected]
results = []
for label, executable, options in jobs:
    path = args.build.resolve() / executable
    # JUCE console target locations vary; resolve only this exact executable.
    if not path.is_file():
        matches = [p for p in args.build.rglob(executable) if p.is_file()]
        if len(matches) != 1:
            raise RuntimeError(f'Expected one {executable}, found {matches}')
        path = matches[0].resolve()
    command = ['/usr/bin/arch', '-' + args.arch, str(path)] + options
    env = os.environ.copy()
    for key in ['NOHARM_XPOSE_SR', 'NOHARM_XPOSE_QUICK', 'NOHARM_XPOSE_SEMIS', 'NOHARM_SOAK_SR']:
        env.pop(key, None)
    if label.startswith('long-audio-'):
        env['NOHARM_SOAK_SR'] = label.rsplit('-', 1)[1]
    record = {'name': label, 'command': command,
              'executable_sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
              'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'architecture': args.arch,
              'test_environment': {k: v for k, v in env.items() if k.startswith('NOHARM_')}}
    print('START ' + label, flush=True)
    start = time.monotonic()
    with (args.out / (label + '.log')).open('w') as log:
        try:
            result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, env=env, timeout=7200)
            record['exit_code'] = result.returncode
        except subprocess.TimeoutExpired:
            record['exit_code'] = None
            record['timed_out'] = True
    record['elapsed_seconds'] = time.monotonic() - start
    record['executable_sha256_after'] = hashlib.sha256(path.read_bytes()).hexdigest()
    record['executable_unchanged'] = record['executable_sha256_after'] == record['executable_sha256']
    results.append(record)
    (args.out/'results.json').write_text(json.dumps(results, indent=2)+'\n')
    print(('PASS ' if record['exit_code'] == 0 else 'FAIL ') + label + f" ({record['elapsed_seconds']:.1f}s)", flush=True)
raise SystemExit(0 if all(r['exit_code'] == 0 and r['executable_unchanged'] for r in results) else 1)
