#!/usr/bin/env python3
"""Create a fresh delivery from an exact candidate and explicitly selected evidence."""
from pathlib import Path
import argparse
import datetime
import gzip
import hashlib
import importlib.util
import io
import json
import os
import shutil
import subprocess
import tarfile
import tempfile
import zipfile


def sha(path):
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(chunk)
    return digest.hexdigest()


def run(*command):
    return subprocess.check_output(command, text=True).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--candidate', required=True, type=Path)
    parser.add_argument('--expected-manifest-sha256', required=True)
    parser.add_argument('--readme', required=True, type=Path)
    parser.add_argument('--report', required=True, type=Path)
    parser.add_argument('--evidence-list', required=True, type=Path,
                        help='JSON list of exact file paths relative to the workspace; no directory expansion')
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    base = Path(__file__).resolve().parent
    workspace = base.parent.parent
    source = base.parent / 'autopitch-recovery/source'
    candidate = args.candidate.resolve()
    output = args.output.resolve()
    if output.exists():
        parser.error('output must be a new directory; existing deliveries are immutable')
    if run('git', '-C', str(source), 'status', '--porcelain'):
        parser.error('source must be clean')
    commit = run('git', '-C', str(source), 'rev-parse', 'HEAD')
    manifest_bytes = (candidate / 'manifest.json').read_bytes()
    manifest_digest = hashlib.sha256(manifest_bytes).hexdigest()
    if manifest_digest != args.expected_manifest_sha256:
        parser.error('candidate manifest does not match the qualified identity')
    manifest = json.loads(manifest_bytes)
    if manifest['source_commit'] != commit or manifest['source_diff_sha256'] != hashlib.sha256(b'').hexdigest():
        parser.error('candidate does not identify the current clean source commit')
    expected = {}
    for item in manifest['files']:
        name = item['path']
        if Path(name).is_absolute() or '..' in Path(name).parts or name in expected or name == 'manifest.json':
            parser.error('invalid or duplicate candidate path: ' + name)
        expected[name] = item['sha256']
        if sha(candidate / item['path']) != item['sha256']:
            parser.error('candidate changed: ' + item['path'])
    expected['manifest.json'] = manifest_digest
    actual_names = {path.relative_to(candidate).as_posix() for path in candidate.rglob('*')
                    if path.is_file() or path.is_symlink()}
    if actual_names != set(expected):
        parser.error('candidate contains missing or unlisted files')
    readme = args.readme.read_text()
    report = args.report.read_bytes()
    if commit not in readme or commit.encode() not in report:
        parser.error('README and report must identify the exact source commit')
    evidence = []
    names = set()
    for name in json.loads(args.evidence_list.read_text()):
        path = (workspace / name).resolve()
        relative = path.relative_to(workspace).as_posix()
        if relative in names or relative == 'evidence-inventory.json' or not path.is_file():
            parser.error('duplicate or missing evidence file: ' + name)
        names.add(relative)
        evidence.append((path, relative, sha(path), path.stat().st_size))
    tracked = subprocess.check_output(['git', '-C', str(source), 'ls-files', '-z']).decode().split('\0')
    inventory = []
    for name in filter(None, tracked):
        path = source / name
        if path.is_symlink():
            kind, digest = 'symlink', hashlib.sha256(os.readlink(path).encode()).hexdigest()
        elif path.is_file():
            kind, digest = 'file', sha(path)
        else:
            parser.error('unmaterialized tracked source: ' + name)
        inventory.append({'path': name, 'type': kind, 'sha256': digest})
    source_record = {'source_commit': commit, 'files': inventory,
                     'scope': 'Complete tracked repaired source. Not an assertion of exact historical October 18 source recovery.'}
    output.mkdir(parents=True)
    incomplete = output / 'INCOMPLETE.txt'
    incomplete.write_text('Assembly is incomplete. A verified delivery requires delivery-manifest.json.\n')
    source_archive = output / 'AutoPitch-Source.tar.gz'
    with tempfile.TemporaryDirectory(prefix='delivery-', dir=base) as temporary:
        temporary = Path(temporary)
        raw = temporary / 'source.tar'
        with raw.open('wb') as stream:
            subprocess.run(['git', '-C', str(source), 'archive', '--format=tar',
                            '--prefix=auto-pitch-source/', commit], stdout=stream, check=True)
        data = (json.dumps(source_record, indent=2) + '\n').encode()
        with tarfile.open(raw, 'a') as archive:
            info = tarfile.TarInfo('auto-pitch-source/RECOVERY_SOURCE_MANIFEST.json')
            info.size, info.mode, info.mtime = len(data), 0o644, 0
            archive.addfile(info, io.BytesIO(data))
        with raw.open('rb') as incoming, gzip.open(source_archive, 'wb', compresslevel=6) as outgoing:
            shutil.copyfileobj(incoming, outgoing)
        with tarfile.open(source_archive) as archive:
            archive.extractall(temporary / 'verify', filter='data')
        verified = temporary / 'verify/auto-pitch-source'
        spec = importlib.util.spec_from_file_location('packager', verified / 'scripts/package_autopitch_recovery.py')
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        identity = module.source_identity(verified)
        if identity['source_snapshot_verified_files'] != len(inventory):
            raise RuntimeError('source archive failed inventory verification')
        (output / 'source-verification.json').write_text(json.dumps(identity, indent=2) + '\n')
    plugin_archive = output / 'AutoPitch-AU-VST3.zip'
    subprocess.run(['/usr/bin/ditto', '-c', '-k', '--sequesterRsrc', '--keepParent',
                    str(candidate), str(plugin_archive)], check=True)
    with zipfile.ZipFile(plugin_archive, 'a', compression=zipfile.ZIP_DEFLATED) as archive:
        archive.writestr('README.txt', readme)
    with zipfile.ZipFile(plugin_archive) as archive:
        content_names = [info.filename for info in archive.infolist()
                         if not info.is_dir() and not info.filename.startswith('__MACOSX/')]
        expected_zip = {candidate.name + '/' + name: digest for name, digest in expected.items()}
        expected_zip['README.txt'] = hashlib.sha256(readme.encode()).hexdigest()
        if len(content_names) != len(set(content_names)) or set(content_names) != set(expected_zip):
            raise RuntimeError('plugin archive contains missing, duplicate or unlisted files')
        for name, digest in expected_zip.items():
            if hashlib.sha256(archive.read(name)).hexdigest() != digest:
                raise RuntimeError('plugin archive differs from qualified manifest: ' + name)
    with tempfile.TemporaryDirectory(prefix='plugin-verify-', dir=base) as temporary:
        subprocess.run(['/usr/bin/ditto', '-x', '-k', str(plugin_archive), temporary], check=True)
        extracted = Path(temporary) / candidate.name
        for name, digest in expected.items():
            if sha(extracted / name) != digest:
                raise RuntimeError('extracted plugin file failed verification: ' + name)
        for bundle in list(extracted.rglob('*.component')) + list(extracted.rglob('*.vst3')):
            subprocess.run(['/usr/bin/codesign', '--verify', '--deep', '--strict', str(bundle)], check=True)
    evidence_archive = output / 'AutoPitch-Evidence.zip'
    entries = []
    with zipfile.ZipFile(evidence_archive, 'x', compression=zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for path, relative, digest, size in evidence:
            # Write and hash the same bytes, never a second independently read
            # source snapshot. An active/appending log cannot silently enter.
            written_digest = hashlib.sha256()
            written_size = 0
            with path.open('rb') as incoming, archive.open(relative, 'w') as outgoing:
                for chunk in iter(lambda: incoming.read(1024 * 1024), b''):
                    outgoing.write(chunk)
                    written_digest.update(chunk)
                    written_size += len(chunk)
            if written_digest.hexdigest() != digest or written_size != size:
                raise RuntimeError('evidence changed during assembly: ' + relative)
            entries.append({'path': relative, 'sha256': digest, 'bytes': size})
        archive.writestr('evidence-inventory.json', json.dumps({'source_commit': commit, 'files': entries}, indent=2) + '\n')
    (output / 'README.txt').write_text(readme)
    (output / 'AutoPitch-Review.html').write_bytes(report)
    record = {'created_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'status': 'complete; archive identities verified',
              'source_commit': commit, 'candidate_manifest_sha256': manifest_digest,
              'verified_source_files': len(inventory), 'evidence_files': len(entries),
              'files': [{'path': path.name, 'bytes': path.stat().st_size, 'sha256': sha(path)}
                        for path in sorted(output.iterdir()) if path.is_file() and path != incomplete],
              'qualification': 'See the review and original logs. Successful packaging is not a quality score or release certification.'}
    (output / 'delivery-manifest.json').write_text(json.dumps(record, indent=2) + '\n')
    incomplete.unlink()
    print(json.dumps(record, indent=2))


if __name__ == '__main__':
    main()
