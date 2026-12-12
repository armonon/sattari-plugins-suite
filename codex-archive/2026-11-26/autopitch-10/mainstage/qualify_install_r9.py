#!/usr/bin/env python3
"""Pinned, reversible R9 AU installation for MainStage qualification only."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent
CANDIDATE = ROOT.parent / 'candidate-r9'
MANIFEST_SHA = 'ef6d178a2a5481f1079182a5d8dbc0fc034f5259fac6971d9b157e9830a822b1'
ORIGINAL_BINARY_SHA = '0277f31337be92dafa14029ef19c89a0336a396f6adcde689f6c476f3a7ac7e2'
NAME = 'Sattari Auto Pitch.component'
INSTALLED = Path.home() / 'Library/Audio/Plug-Ins/Components' / NAME
TX = ROOT / 'r9-installation'
BACKUP = TX / 'original' / NAME
TESTED = TX / 'tested' / NAME
STAGE = INSTALLED.parent / '.autopitch-r9-qualification-staging'
RECORD = TX / 'transaction.json'


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def inventory(base):
    return {str(p.relative_to(base)): {'symlink': os.readlink(p)} if p.is_symlink()
            else {'bytes': p.stat().st_size, 'sha256': sha(p)}
            for p in sorted(base.rglob('*')) if p.is_file() or p.is_symlink()}


def save(record, status):
    record.update(status=status, updated_utc=datetime.datetime.now(datetime.timezone.utc).isoformat())
    if RECORD.is_symlink() or (RECORD.exists() and not RECORD.is_file()):
        raise RuntimeError('Unexpected transaction record path; preserving it')
    # Exclusive temporary files also preserve a stale/foreign transaction.tmp.
    with tempfile.NamedTemporaryFile(mode='w', prefix='.transaction-', suffix='.tmp',
                                     dir=RECORD.parent, delete=False) as stream:
        temp = Path(stream.name)
        stream.write(json.dumps(record, indent=2) + '\n')
        stream.flush()
        os.fsync(stream.fileno())
    try:
        temp.replace(RECORD)
    finally:
        temp.unlink(missing_ok=True)


def present(path):
    return path.exists() or path.is_symlink()


def bundle_kind(path, original, candidate):
    if not present(path):
        return 'absent'
    if path.is_symlink() or not path.is_dir():
        return 'unexpected'
    actual = inventory(path)
    if actual == original:
        return 'original'
    if actual == candidate:
        return 'candidate'
    return 'unexpected'


def move_verified(source, destination, expected):
    if source.is_symlink() or not source.is_dir() or inventory(source) != expected:
        raise RuntimeError('Source bundle changed; preserving all paths: ' + str(source))
    if present(destination):
        raise RuntimeError('Destination already exists; preserving it: ' + str(destination))
    source.rename(destination)
    if inventory(destination) != expected:
        raise RuntimeError('Moved bundle differs; retaining it for inspection: ' + str(destination))


def restore_transaction(record):
    """Recover from the validated filesystem state, including interrupted moves.

    Journal labels describe progress; they are not a precondition for recovery.
    Every move has a verified source and an absent destination. Unexpected
    objects are never replaced or removed.
    """
    if record.get('candidate_manifest_sha256') != MANIFEST_SHA:
        raise RuntimeError('Transaction belongs to a different candidate')
    for key, path in [('installed', INSTALLED), ('backup', BACKUP), ('tested', TESTED)]:
        if record.get(key) != str(path):
            raise RuntimeError('Transaction path changed: ' + key)
    original, candidate = record['original_inventory'], record['candidate_inventory']
    if original.get('Contents/MacOS/Sattari Auto Pitch', {}).get('sha256') != ORIGINAL_BINARY_SHA:
        raise RuntimeError('Transaction original binary does not match the pinned original')
    if not candidate or candidate == original:
        raise RuntimeError('Invalid candidate inventory')
    for directory in [TX, BACKUP.parent, TESTED.parent]:
        if present(directory) and (directory.is_symlink() or not directory.is_dir()):
            raise RuntimeError('Unexpected transaction directory; preserving it: ' + str(directory))
    states = {name: bundle_kind(path, original, candidate)
              for name, path in [('installed', INSTALLED), ('backup', BACKUP),
                                 ('tested', TESTED), ('stage', STAGE)]}
    if any(value == 'unexpected' for value in states.values()):
        raise RuntimeError('Unexpected bundle path; no recovery moves performed: ' + json.dumps(states))
    if states['backup'] not in ('absent', 'original') or states['tested'] not in ('absent', 'candidate') \
            or states['stage'] not in ('absent', 'candidate'):
        raise RuntimeError('Bundle found in an unexpected role; preserving all paths: ' + json.dumps(states))
    if states['installed'] == 'original':
        save(record, 'original installation restored; transaction artifacts preserved')
        return
    if states['backup'] != 'original':
        raise RuntimeError('Verified original backup unavailable; preserving all paths')
    moved_candidate = False
    if states['installed'] == 'candidate':
        if states['tested'] != 'absent':
            raise RuntimeError('Tested destination occupied; preserving both candidate bundles')
        TESTED.parent.mkdir(exist_ok=True)
        save(record, 'preparing original restoration')
        move_verified(INSTALLED, TESTED, candidate)
        moved_candidate = True
    elif states['installed'] != 'absent':
        raise RuntimeError('Installed path is not recoverable')
    save(record, 'verified original backup ready for restoration')
    try:
        move_verified(BACKUP, INSTALLED, original)
    except BaseException:
        # A failed rename should leave the previously installed candidate usable
        # when this invocation moved it. Never overwrite an object which appeared.
        if moved_candidate and not present(INSTALLED) \
                and bundle_kind(TESTED, original, candidate) == 'candidate':
            move_verified(TESTED, INSTALLED, candidate)
            save(record, 'restoration deferred; candidate and original backup preserved')
        raise
    save(record, 'original installation restored; transaction artifacts preserved')


def check_candidate():
    manifest = CANDIDATE / 'manifest.json'
    if sha(manifest) != MANIFEST_SHA:
        raise RuntimeError('Candidate manifest changed')
    data = json.loads(manifest.read_text())
    relative = 'bundles/AU/' + NAME
    bundle = CANDIDATE / relative
    expected = {row['path'][len(relative) + 1:]: {k: v for k, v in row.items() if k != 'path'}
                for row in data['files'] if row['path'].startswith(relative + '/')}
    if not expected or inventory(bundle) != expected:
        raise RuntimeError('Candidate AU inventory differs from pinned manifest')
    subprocess.run(['/usr/bin/codesign', '--verify', '--deep', '--strict', str(bundle)], check=True)
    return bundle, expected


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['preflight', 'install', 'restore', 'status'])
    args = parser.parse_args()
    if args.action == 'status':
        print(RECORD.read_text() if RECORD.exists() else 'No R9 installation transaction')
        return
    if not isinstance(MANIFEST_SHA, str) or len(MANIFEST_SHA) != 64:
        raise RuntimeError('Final R9 manifest identity is pending; no installation or restoration permitted')
    if args.action in ('preflight', 'install'):
        bundle, expected = check_candidate()
        if any(present(path) for path in [RECORD, TX, BACKUP, STAGE]):
            raise RuntimeError('An R9 transaction or staging path already exists; refusing to overwrite')
        if not INSTALLED.is_dir() or INSTALLED.is_symlink():
            raise RuntimeError('Original installed AU missing or is a symlink')
        before = inventory(INSTALLED)
        if before['Contents/MacOS/Sattari Auto Pitch']['sha256'] != ORIGINAL_BINARY_SHA:
            raise RuntimeError('Installed AU is no longer the previously restored original')
        if ROOT.stat().st_dev != INSTALLED.parent.stat().st_dev:
            raise RuntimeError('Atomic backup requires the same filesystem')
        if args.action == 'preflight':
            print(json.dumps({'preflight_passed': True, 'candidate_manifest_sha256': MANIFEST_SHA,
                              'installed_original_sha256': before['Contents/MacOS/Sattari Auto Pitch']['sha256'],
                              'mutation_performed': False}, indent=2))
            return
        TX.mkdir()
        BACKUP.parent.mkdir()
        record = {'scope': 'Temporary MainStage qualification; restore original after test',
                  'candidate_manifest_sha256': MANIFEST_SHA,
                  'installed': str(INSTALLED), 'backup': str(BACKUP), 'tested': str(TESTED),
                  'candidate': str(bundle), 'original_inventory': before, 'candidate_inventory': expected}
        save(record, 'preparing staging copy')
        subprocess.run(['/usr/bin/ditto', str(bundle), str(STAGE)], check=True)
        if inventory(STAGE) != expected:
            raise RuntimeError('Staged AU differs')
        subprocess.run(['/usr/bin/codesign', '--verify', '--deep', '--strict', str(STAGE)], check=True)
        save(record, 'staging verified; preparing original backup')
        move_verified(INSTALLED, BACKUP, before)
        try:
            move_verified(STAGE, INSTALLED, expected)
        except BaseException:
            restore_transaction(record)
            raise
        if inventory(BACKUP) != before or inventory(INSTALLED) != expected:
            raise RuntimeError('Post-install inventory mismatch; originals retained in backup')
        save(record, 'R9 candidate installed; original preserved')
    else:
        if RECORD.is_symlink():
            raise RuntimeError('Unexpected transaction record symlink; preserving it')
        record = json.loads(RECORD.read_text())
        restore_transaction(record)
    print(json.dumps({'status': record['status'], 'transaction': str(RECORD)}, indent=2))


if __name__ == '__main__':
    main()
