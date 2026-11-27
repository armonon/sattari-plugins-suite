#!/usr/bin/env python3
"""Stage a reproducible, portable internal AU/VST3 candidate without installing it."""
import argparse
import hashlib
import json
import shutil
import subprocess
from pathlib import Path


def command(*args):
    return subprocess.run(args, check=True, text=True, capture_output=True).stdout


def digest(path):
    value = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            value.update(chunk)
    return value.hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    source = Path(__file__).resolve().parents[1]
    destination = args.output.resolve()
    if destination.exists():
        raise SystemExit('Output must be a new directory; existing evidence is never overwritten.')
    destination.mkdir(parents=True)
    runtime = source / 'third_party/onnxruntime-1.22.0/lib/libonnxruntime.1.22.0.dylib'
    report = {'status': 'internal candidate; qualification recorded separately',
              'source_commit': command('git', '-C', str(source), 'rev-parse', 'HEAD').strip(),
              'source_diff_sha256': hashlib.sha256(command('git', '-C', str(source), 'diff', 'HEAD').encode()).hexdigest(),
              'bundles': [], 'files': []}
    for format_name, extension in [('AU', 'component'), ('VST3', 'vst3')]:
        name = 'Sattari Auto Pitch.' + extension
        original = args.build.resolve() / 'SattariAutoPitch_artefacts/Release' / format_name / name
        bundle = destination / 'bundles' / format_name / name
        shutil.copytree(original, bundle, symlinks=True)
        binary = bundle / 'Contents/MacOS/Sattari Auto Pitch'
        frameworks = bundle / 'Contents/Frameworks'
        frameworks.mkdir(exist_ok=True)
        shutil.copy2(runtime, frameworks / runtime.name)
        linked = command('/usr/bin/otool', '-L', str(binary))
        dependency = '@loader_path/../Frameworks/' + runtime.name
        for line in linked.splitlines():
            current = line.strip().split(' (', 1)[0]
            if runtime.name in current and current != dependency:
                command('/usr/bin/install_name_tool', '-change', current, dependency, str(binary))
        # Remove build-machine search paths. Dependency resolution uses the
        # embedded relative Frameworks path, never a checkout or user library.
        commands = command('/usr/bin/otool', '-l', str(binary)).splitlines()
        paths = set()
        for i, line in enumerate(commands):
            if line.strip() == 'cmd LC_RPATH':
                value = commands[i + 2].strip().removeprefix('path ').split(' (offset', 1)[0]
                if value.startswith('/') and not value.startswith(('/System/', '/usr/lib/')):
                    paths.add(value)
        for value in paths:
            command('/usr/bin/install_name_tool', '-delete_rpath', value, str(binary))
        command('/usr/bin/codesign', '--force', '--sign', '-', str(frameworks / runtime.name))
        command('/usr/bin/codesign', '--force', '--deep', '--sign', '-', str(bundle))
        command('/usr/bin/codesign', '--verify', '--deep', '--strict', str(bundle))
        report['bundles'].append({'format': format_name, 'path': str(bundle.relative_to(destination)),
            'architectures': command('/usr/bin/lipo', '-archs', str(binary)).strip(),
            'dependencies': command('/usr/bin/otool', '-L', str(binary)),
            'binary_sha256': digest(binary), 'runtime_sha256': digest(frameworks / runtime.name)})
    licenses = destination / 'Licenses'
    licenses.mkdir()
    shutil.copytree(source/'third_party/onnxruntime-1.22.0/licenses', licenses/'ONNX-Runtime-1.22.0')
    for origin, target in [('third_party/rubberband/COPYING', 'RubberBand-COPYING.txt'),
                           ('third_party/JUCE/LICENSE.md', 'JUCE-LICENSE.md'),
                           ('third_party/ARA_SDK/NOTICE.txt', 'ARA-NOTICE.txt'),
                           ('plugins/auto-pitch/models/CREPE-LICENSE.txt', 'CREPE-LICENSE.txt')]:
        path = source/origin
        if not path.is_file():
            raise SystemExit('Required notice missing: ' + str(path))
        shutil.copy2(path, licenses/target)
    for path in sorted(destination.rglob('*')):
        if path.is_file():
            report['files'].append({'path': str(path.relative_to(destination)),
                                    'bytes': path.stat().st_size, 'sha256': digest(path)})
    (destination/'manifest.json').write_text(json.dumps(report, indent=2)+'\n')
    print(json.dumps({'candidate':str(destination),'bundles':report['bundles']},indent=2))


if __name__ == '__main__':
    main()
