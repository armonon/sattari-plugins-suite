#!/usr/bin/env python3
"""Run only root-released R9 native focused10, preserving identity evidence."""
from pathlib import Path
import ast
import datetime
import hashlib
import json
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
BASE = HERE.parent
REPO = BASE.parent / 'autopitch-recovery/source'
BUILD = BASE.parent / 'autopitch-recovery/build'
COMMIT = 'b2fc838797c05e42b11cc6bf9c7c6e203228bba2'
MANIFEST = 'ef6d178a2a5481f1079182a5d8dbc0fc034f5259fac6971d9b157e9830a822b1'
EVALUATOR = 'daafcfdefeafe1937cc61bbd0240d916cde01dec212e218053bde79665c88ff6'


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def write_new(path, value):
    with path.open('x') as stream:
        stream.write(json.dumps(value, indent=2) + '\n')


def git(*args):
    return subprocess.check_output(['git', '-C', str(REPO), *args], text=True).strip()


def main():
    plan = json.loads((HERE / 'r9-frozen-source-qualification-plan.json').read_text())
    qualifier = REPO / 'scripts/qualify_autopitch_recovery.py'
    assert git('rev-parse', 'HEAD') == COMMIT and not git('status', '--porcelain')
    assert sha(qualifier) == plan['qualifier_sha256']
    provenance_path = BASE / 'build-r9-provenance.json'
    proof = json.loads(provenance_path.read_text())
    handoff_path = BASE / 'candidate-r9-handoff.json'
    handoff = json.loads(handoff_path.read_text())
    assert proof['passed'] and proof['verification_files_unchanged']
    assert proof['source_commit'] == proof['source_commit_after'] == COMMIT
    assert proof['source_clean_before'] and proof['source_clean_after']
    assert proof['exact_target_verification_exit'] == 0
    assert 'ninja: no work to do.' in proof['exact_target_verification_output']
    assert handoff['source_commit'] == COMMIT and handoff['manifest_sha256'] == MANIFEST
    assert handoff['vocal_evaluator_sha256'] == EVALUATOR
    package = BASE / 'candidate-r9'
    manifest_path = package / 'manifest.json'
    assert sha(manifest_path) == MANIFEST
    manifest = json.loads(manifest_path.read_text())
    assert manifest['source_commit'] == COMMIT
    package_hashes = {}
    for row in manifest['files']:
        path = (package / row['path']).resolve()
        assert package.resolve() in path.parents
        assert path.stat().st_size == row['bytes'] and sha(path) == row['sha256']
        package_hashes[row['path']] = row['sha256']
    for kind, digest in handoff['bundle_hashes'].items():
        assert [v for k, v in package_hashes.items() if k.startswith('bundles/' + kind + '/') and '/Contents/MacOS/' in k] == [digest]
    assert sha(BUILD / 'AutoPitchVocalEvaluation') == EVALUATOR
    built = proof['built_files']
    assert all(sha(BUILD / path) == digest for path, digest in built.items())
    tree = ast.parse(qualifier.read_text())
    jobs = next(ast.literal_eval(n.value) for n in tree.body if isinstance(n, ast.Assign) and any(isinstance(t, ast.Name) and t.id == 'jobs' for t in n.targets))
    assert len(jobs) == 32
    binaries = {}
    for name in sorted({j[1] for j in jobs}):
        path = BUILD / name
        arches = subprocess.check_output(['/usr/bin/lipo', '-archs', str(path)], text=True).strip()
        assert set(arches.split()) == {'arm64', 'x86_64'}
        binaries[name] = {'path': str(path), 'sha256': sha(path), 'architectures': arches}
    command = plan['commands']['native_focused']
    selected = set(command[command.index('--select') + 1].split(','))
    assert len(selected) == 10 and 'live-yin' in selected
    out = Path(command[command.index('--out') + 1])
    assert not out.exists()
    preflight = {'created_utc': utc(), 'source_commit': COMMIT, 'source_clean': True,
                 'qualifier_sha256': sha(qualifier), 'build_provenance_sha256': sha(provenance_path),
                 'handoff_sha256': sha(handoff_path), 'package_manifest_sha256': MANIFEST,
                 'package_files': package_hashes, 'build_files': built, 'binaries': binaries,
                 'jobs': jobs, 'command': command, 'selected': sorted(selected),
                 'release': 'Native focused10 only; root explicitly released. Broader DSP/corpus/listening/UI remain held.',
                 'scope': 'Functional correctness; concurrent canonical proof and harness compilation may contend. No CPU/device qualification.'}
    write_new(HERE / 'r9-contract-preflight.json', preflight)
    print('R9 preflight passed: all build/package members and 29 contract executable identities verified.', flush=True)
    started = time.monotonic()
    result = subprocess.run(command)
    records = json.loads((out / 'results.json').read_text())
    post = {'completed_utc': utc(), 'exit_code': result.returncode,
            'elapsed_seconds': time.monotonic() - started,
            'source_commit_after': git('rev-parse', 'HEAD'),
            'source_clean_after': not git('status', '--porcelain'),
            'qualifier_unchanged': sha(qualifier) == preflight['qualifier_sha256'],
            'build_provenance_unchanged': sha(provenance_path) == preflight['build_provenance_sha256'],
            'handoff_unchanged': sha(handoff_path) == preflight['handoff_sha256'],
            'package_manifest_unchanged': sha(manifest_path) == MANIFEST,
            'package_files_unchanged': all(sha(package / p) == h for p, h in package_hashes.items()),
            'build_files_unchanged': {p: sha(BUILD / p) == h for p, h in built.items()},
            'binaries_unchanged': {n: sha(Path(r['path'])) == r['sha256'] for n, r in binaries.items()},
            'jobs': records, 'raw_files': {str(p): sha(p) for p in sorted(out.iterdir()) if p.is_file()},
            'scope': 'Native focused10 only. No remaining/Rosetta/corpus/listening launch; holding for root quiet CPU release.'}
    identity_ok = (post['source_commit_after'] == COMMIT and post['source_clean_after']
                   and all(post[k] for k in ['qualifier_unchanged', 'build_provenance_unchanged', 'handoff_unchanged', 'package_manifest_unchanged', 'package_files_unchanged'])
                   and all(post['build_files_unchanged'].values()) and all(post['binaries_unchanged'].values()))
    post['passed'] = (result.returncode == 0 and identity_ok and len(records) == 10
                      and {r['name'] for r in records} == selected
                      and all(r['exit_code'] == 0 and r['executable_unchanged'] for r in records))
    write_new(HERE / 'r9-native-focused-checkpoint.json', post)
    print(json.dumps({'passed': post['passed'], 'jobs': len(records), 'all_identities_unchanged': identity_ok,
                      'seconds': post['elapsed_seconds'], 'status': 'Stopped after focused10; awaiting quiet CPU release.'}), flush=True)
    return 0 if post['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
