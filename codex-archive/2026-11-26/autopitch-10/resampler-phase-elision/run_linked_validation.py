#!/usr/bin/env python3
"""Link the expanded probe to an actual frozen RubberBand build archive."""
from pathlib import Path
import argparse, hashlib, json, shutil, subprocess, datetime

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
def sha(path): return hashlib.sha256(path.read_bytes()).hexdigest()
def rows(path):
    return [dict(token.split('=', 1) for token in line.split()[1:])
            for line in path.read_text().splitlines() if line.startswith('CASE ')]

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--revision', choices=['r7', 'r8', 'r8-interim'], required=True)
    parser.add_argument('--source-commit', default=None)
    parser.add_argument('--archive', type=Path, required=True)
    parser.add_argument('--audit-library', type=Path, required=True)
    parser.add_argument('--expected-archive-sha256', required=True)
    parser.add_argument('--execute-after-build-ready', action='store_true')
    args = parser.parse_args()
    if not args.execute_after_build_ready: parser.error('Explicit completed-build confirmation required')
    if sha(args.archive) != args.expected_archive_sha256: raise RuntimeError('Archive hash mismatch')
    destination = HERE / ('linked-' + args.revision)
    if destination.exists(): raise RuntimeError('Refusing to overwrite frozen linked validation')
    destination.mkdir()
    for source in [args.archive, args.audit_library]: shutil.copy2(source, destination / source.name)
    archive = destination / args.archive.name
    audit = destination / args.audit_library.name
    assert sha(archive) == args.expected_archive_sha256 and sha(audit) == sha(args.audit_library)
    common = ROOT / 'work/autopitch-recovery/source/third_party/rubberband/src/common'
    if sha(common / 'BQResampler.h') != sha(HERE / 'BQResampler.h'):
        raise RuntimeError('BQ header changed; do not link against a mismatched frozen class layout')
    audit_header = ROOT / 'work/autopitch-recovery/source/plugins/auto-pitch/tests/AllocationAudit.h'
    shutil.copy2(audit_header, destination / audit_header.name)
    binary = destination / 'expanded-linked'
    command = ['/usr/bin/clang++', '-std=c++17', '-O3', '-arch', 'arm64', '-arch', 'x86_64',
               '-DHAVE_POSIX_MEMALIGN', '-I' + str(HERE), '-I' + str(destination), '-I' + str(common),
               str(HERE / 'linked_extended_probe.cpp'), str(archive), str(audit), '-framework', 'Accelerate',
               '-Wl,-rpath,' + str(destination), '-o', str(binary)]
    with (destination / 'build.log').open('w') as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
    record = {'revision': args.revision, 'source_commit': args.source_commit, 'created_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'method': 'Actual build archive including Apple vDSP; no copied vendor implementation compiled into the probe. All-API positive/negative controls, expanded288 mixed-mode cases, output+pending-timing hashes. Functional contention, no CPU qualification.',
              'compile_command': command, 'archive_sha256': sha(archive), 'audit_sha256': sha(audit),
              'binary_sha256_before': sha(binary), 'probe_source_sha256': sha(HERE / 'linked_extended_probe.cpp'),
              'frozen_bq_header_sha256': sha(HERE / 'BQResampler.h'), 'runs': []}
    for architecture in ['arm64', 'x86_64']:
        output = destination / (architecture + '.log')
        with output.open('w') as log:
            run = subprocess.run(['/usr/bin/arch', '-' + architecture, str(binary)], stdout=log, stderr=subprocess.STDOUT)
        current = rows(output)
        item = {'architecture': architecture, 'exit_code': run.returncode, 'cases': len(current), 'log_sha256': sha(output)}
        if run.returncode or len(current) != 288: raise RuntimeError('Expanded linked functional check failed: ' + str(item))
        if args.revision != 'r7':
            baseline = rows(HERE / 'linked-r7' / (architecture + '.log'))
            assert len(baseline) == len(current) == 288
            keys = ['rate', 'quality', 'mode', 'transition', 'channels', 'block']
            changed = []
            for old, new in zip(baseline, current):
                assert all(old[k] == new[k] for k in keys)
                if old['hash'] != new['hash'] or old['frames'] != new['frames']:
                    changed.append({'case': {k: new[k] for k in keys}, 'r7': old, 'r8': new})
            item.update(r7_output_and_pending_timing_hashes_identical=not changed, changed_cases=changed)
        record['runs'].append(item)
    record['binary_sha256_after'] = sha(binary)
    assert record['binary_sha256_before'] == record['binary_sha256_after']
    (destination / 'manifest.json').write_text(json.dumps(record, indent=2) + '\n')
    print(json.dumps(record['runs'], indent=2))
    return 0 if all(r.get('r7_output_and_pending_timing_hashes_identical', True) for r in record['runs']) else 1

if __name__ == '__main__': raise SystemExit(main())
