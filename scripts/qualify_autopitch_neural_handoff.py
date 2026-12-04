#!/usr/bin/env python3
"""Build and run the real-model neural ownership contract outside the checkout.

Requires the Apple C++ toolchain and the recovered, pinned ONNX Runtime/model.
No fallback-only run is accepted as neural qualification. --tsan additionally
instruments the test and tracker; the prebuilt ONNX library is not instrumented.
"""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import time


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, required=True,
                        help='New output directory outside the source checkout')
    parser.add_argument('--arch', choices=['arm64', 'x86_64'], default=platform.machine())
    parser.add_argument('--tsan', action='store_true', help='Enable ThreadSanitizer')
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    out = args.out.resolve()
    if sys.platform != 'darwin':
        parser.error('This recovered package contains the macOS ONNX runtime; run this qualification on macOS.')
    if out == root or root in out.parents:
        parser.error('--out must be outside the source checkout')
    if out.exists():
        parser.error('--out must be new so previous evidence cannot be overwritten')
    compiler = shutil.which('clang++')
    if not compiler:
        parser.error('Apple clang++ was not found')
    test = root/'plugins/auto-pitch/tests/neural_handoff_contract.cpp'
    header = root/'core/include/sattari_audio_core/SattariCrepePitch.h'
    model = root/'plugins/auto-pitch/models/crepe.onnx'
    model_release = root/'plugins/auto-pitch/models/model-release.json'
    onnx = root/'third_party/onnxruntime-1.22.0'
    runtime = onnx/'lib/libonnxruntime.1.22.0.dylib'
    for path in (test, header, model, model_release, runtime, onnx/'include/onnxruntime_cxx_api.h'):
        if not path.is_file():
            parser.error(f'Required recovered dependency missing: {path}')
    expected_model = next(item['sha256'] for item in json.loads(model_release.read_text())['models']
                          if item['filename'] == model.name)
    if sha(model) != expected_model:
        parser.error('CREPE model does not match model-release.json')
    out.mkdir(parents=True)
    binary = out/'neural-handoff-contract'
    command = [compiler, '-O1' if args.tsan else '-O2', '-std=c++17', '-pthread',
               '-arch', args.arch, '-DSATTARI_HAS_ONNX=1', '-I'+str(root/'core/include'),
               '-isystem', str(onnx/'include'), str(test), str(runtime),
               '-Wl,-rpath,'+str(onnx/'lib'), '-o', str(binary)]
    if args.tsan:
        command[1:1] = ['-g', '-fsanitize=thread']
    record = {'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'architecture': args.arch, 'thread_sanitizer': args.tsan,
              'scope': 'Actual pinned model; SPSC ownership and timestamp contracts, not DAW or singer-quality acceptance.',
              'compile_command': command,
              'input_sha256': {str(p.relative_to(root)): sha(p) for p in (test, header, model, model_release, runtime)}}
    (out/'manifest.json').write_text(json.dumps(record, indent=2)+'\n')
    env = {key: value for key, value in os.environ.items()
           if not key.startswith('DYLD_') and key != 'LD_LIBRARY_PATH'}
    if args.tsan:
        env['TSAN_OPTIONS'] = 'halt_on_error=0:exitcode=66'
    start = time.monotonic()
    with (out/'build.log').open('w') as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, env=env, timeout=180)
    record['build_exit_code'] = result.returncode
    if result.returncode == 0:
        record['binary_sha256'] = sha(binary)
        run = ['/usr/bin/arch', '-'+args.arch, str(binary), str(model)]
        record['run_command'] = run
        with (out/'test.log').open('w') as log:
            result = subprocess.run(run, stdout=log, stderr=subprocess.STDOUT, env=env, timeout=180)
        record['test_exit_code'] = result.returncode
        record['binary_sha256_after'] = sha(binary)
        text = (out/'test.log').read_text(errors='replace')
        record['summary'] = [line for line in text.splitlines() if line.startswith(('SUMMARY', 'FAIL'))]
        record['sanitizer_reports'] = text.count('WARNING: ThreadSanitizer:')
        record['passed'] = result.returncode == 0 and record['sanitizer_reports'] == 0 and record['binary_sha256'] == record['binary_sha256_after']
        print('\n'.join(record['summary']))
    else:
        record['passed'] = False
    record['elapsed_seconds'] = time.monotonic()-start
    (out/'manifest.json').write_text(json.dumps(record, indent=2)+'\n')
    print(f"{'PASS' if record['passed'] else 'FAIL'} neural handoff: {out}")
    return 0 if record['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
