#!/usr/bin/env python3
"""Build a clean candidate and verify the exact target set is subsequently idle."""
from pathlib import Path
import argparse
import datetime
import hashlib
import json
import os
import shlex
import subprocess
import time


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--revision', required=True)
    parser.add_argument('--expected-commit', required=True)
    parser.add_argument('--jobs', type=int, default=3)
    args = parser.parse_args()
    if Path(args.revision).name != args.revision or not 1 <= args.jobs <= 8:
        parser.error('invalid revision or job count')
    base = Path(__file__).resolve().parent
    source, build = base.parent / 'autopitch-recovery/source', base.parent / 'autopitch-recovery/build'
    script = source / 'scripts/build_autopitch_recovery.sh'
    provenance, log = base / ('build-' + args.revision + '-provenance.json'), base / ('build-' + args.revision + '.log')
    if provenance.exists() or log.exists():
        parser.error('build record/log must be new')
    def git(*arguments):
        return subprocess.check_output(['git', '-C', str(source), *arguments], text=True).strip()
    commit = git('rev-parse', 'HEAD')
    if commit != args.expected_commit or git('status', '--porcelain'):
        parser.error('source is not the expected clean commit')
    script_bytes = script.read_bytes()
    target_text = script_bytes.decode().replace('\\\n', ' ').split('--target', 1)[1]
    targets = shlex.split(target_text)
    if not targets or any(not target.replace('_', '').isalnum() for target in targets):
        parser.error('unable to identify exact build targets')
    command = ['bash', 'scripts/build_autopitch_recovery.sh', str(build), str(args.jobs)]
    record = {'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'source_commit': commit, 'source_clean_before': True,
              'command': command, 'script_sha256': hashlib.sha256(script_bytes).hexdigest(),
              'targets': targets, 'status': 'running',
              'scope': 'Build/provenance only; test execution and package qualification are separate.'}
    provenance.write_text(json.dumps(record, indent=2) + '\n')
    started = time.monotonic()
    with log.open('x') as stream:
        result = subprocess.run(command, cwd=source, stdout=stream, stderr=subprocess.STDOUT)
    record.update(exit_code=result.returncode, elapsed_seconds=time.monotonic()-started,
                  completed_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                  build_log_sha256=sha(log), source_clean_after=not bool(git('status', '--porcelain')),
                  source_commit_after=git('rev-parse', 'HEAD'))
    if result.returncode == 0 and record['source_clean_after'] and record['source_commit_after'] == commit:
        files = [build / target for target in targets if (build / target).is_file()]
        files += [build / 'libsattari_rubberband.a']
        for extension in ('component', 'vst3'):
            files += list((build / 'SattariAutoPitch_artefacts/Release').glob(
                '**/*.' + extension + '/Contents/MacOS/Sattari Auto Pitch'))
        before = {str(path.relative_to(build)): sha(path) for path in files}
        verify_command = ['cmake', '--build', str(build), '--parallel', str(args.jobs), '--target', *targets]
        verification = subprocess.run(verify_command, cwd=source, capture_output=True, text=True)
        after = {str(path.relative_to(build)): sha(path) for path in files}
        record.update(exact_target_verification_command=verify_command,
                      exact_target_verification_exit=verification.returncode,
                      exact_target_verification_output=verification.stdout+verification.stderr,
                      built_files=before, verification_files_unchanged=before==after)
        record['passed'] = verification.returncode == 0 and before == after \
            and 'no work to do' in verification.stdout \
            and not git('status', '--porcelain') and git('rev-parse', 'HEAD') == commit
    else:
        record['passed'] = False
    record['status'] = 'completed' if record['passed'] else 'failed'
    provenance.write_text(json.dumps(record, indent=2) + '\n')
    print(json.dumps({'status': record['status'], 'source_commit': commit,
                      'elapsed_seconds': record['elapsed_seconds'],
                      'record': str(provenance)}, indent=2), flush=True)
    return 0 if record['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
