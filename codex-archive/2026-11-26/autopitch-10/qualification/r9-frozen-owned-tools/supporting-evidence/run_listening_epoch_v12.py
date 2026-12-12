#!/usr/bin/env python3
"""Render the two declared Ultra/Range diagnostic presets; no installation."""
from pathlib import Path
import argparse, array, datetime, hashlib, json, math, os, struct, subprocess, time

PRESETS = {'natural-ultra': 2, 'natural-range': 3}

def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def floats(p):
    data = p.read_bytes()
    assert data[:4] == b'RIFF' and data[8:12] == b'WAVE'
    pos, fmt = 12, None
    while pos + 8 <= len(data):
        tag, size = struct.unpack_from('<4sI', data, pos)
        begin = pos + 8
        if tag == b'fmt ':
            fmt = struct.unpack_from('<HHIIHH', data, begin)
        if tag == b'data':
            assert fmt and fmt[0:3] == (3, 2, 48000) and fmt[-1] == 32
            assert size % 8 == 0 and begin + size <= len(data)
            samples = array.array('f')
            samples.frombytes(data[begin:begin + size])
            assert all(math.isfinite(v) for v in samples), 'nonfinite output'
            return samples
        pos = begin + size + size % 2
    raise ValueError('no float WAV payload')

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bundle', type=Path, required=True)
    parser.add_argument('--input', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--arch', choices=['arm64', 'x86_64'], default='arm64')
    args = parser.parse_args()
    q = Path(__file__).resolve().parent
    source, bundle, out = args.input.resolve(), args.bundle.resolve(), args.out.resolve()
    if out.exists():
        parser.error('--out must be new')
    manifest_path = q / 'harness-manifest-v12-listening-epoch.json'
    manifest = json.loads(manifest_path.read_text())
    harness, cpp = q / 'au-listening-probe-v12', q / 'au-listening-probe-v12.mm'
    assert manifest['status'] == 'frozen compiled renderer', 'renderer not compiled/frozen'
    assert sha(harness) == manifest['binary_sha256'] and sha(cpp) == manifest['source_sha256']
    assert sha(Path(__file__)) == manifest['driver_sha256']
    canonical_path = q.parent / 'live-boundary-diagnostic/canonical-input-manifest.json'
    canonical = json.loads(canonical_path.read_text())
    clip = next(x for x in canonical['clips'] if Path(x['canonical']).resolve() == source)
    assert sha(source) == clip['canonical_sha256'], 'canonical source identity changed'
    provenance = json.loads((q.parent / 'corpus/provenance.json').read_text())
    exe = bundle / 'Contents/MacOS/Sattari Auto Pitch'
    command = ['/usr/bin/arch', '-' + args.arch, str(harness), str(bundle),
               'listening-epoch', str(source), str(out / 'render'), '20']
    env = {k: v for k, v in os.environ.items() if not k.startswith('DYLD_') and k != 'LD_LIBRARY_PATH'}
    env['AUTOPITCH_REQUIRE_BUNDLED_ONNX'] = '1'
    env['SATTARI_SESSION_ID'] = 'autopitch-epoch-listening-' + out.name
    record = {'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'command': command, 'source_path': str(source), 'source_sha256': sha(source),
              'plugin_sha256_before': sha(exe), 'harness_sha256': sha(harness),
              'harness_source_sha256': sha(cpp), 'driver_sha256': sha(Path(__file__)),
              'renderer_manifest_sha256': sha(manifest_path),
              'input_provenance': provenance, 'canonical_input': clip,
              'canonical_manifest_sha256': sha(canonical_path),
              'scope': 'Known-boundary diagnostic material; not a blind holdout or listener verdict. '
                       'Identical .25 linear input gain, no normalization, reported-PDC trim only.'}
    out.mkdir(parents=True)
    def save():
        (out / 'manifest.json').write_text(json.dumps(record, indent=2) + '\n')
    save()
    start = time.monotonic()
    with (out / 'run.log').open('w') as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, env=env, timeout=1800)
    record.update(exit_code=result.returncode, elapsed_seconds=time.monotonic() - start,
                  plugin_sha256_after=sha(exe))
    record['plugin_unchanged'] = record['plugin_sha256_before'] == record['plugin_sha256_after']
    lines = (out / 'run.log').read_text(errors='replace').splitlines()
    record['details'] = [x for x in lines if x.startswith(('LISTENING_', 'SUMMARY', 'FAIL', 'ERROR'))]
    record['passed'] = False
    save()
    expected = {'render-dry.wav'} | {f'render-{p}{suffix}.wav' for p in PRESETS for suffix in ['', '-raw']}
    assert {p.name for p in out.glob('*.wav')} == expected, 'unexpected output set'
    outputs = {}
    for name in sorted(expected):
        path = out / name
        samples = floats(path)
        outputs[name] = {'sha256': sha(path), 'frames': len(samples) // 2, 'peak': max(map(abs, samples))}
        assert 0 < outputs[name]['peak'] < .999, 'headroom/nonzero gate'
    renders = {}
    for line in lines:
        if line.startswith('LISTENING_RENDER '):
            fields = dict(token.split('=', 1) for token in line.split()[1:])
            assert fields['preset'] not in renders, 'duplicate render'
            renders[fields['preset']] = fields
    assert set(renders) == set(PRESETS)
    for name, profile in PRESETS.items():
        fields = renders[name]
        delay = int(fields['latency_samples'])
        assert int(fields['profile']) == profile and delay >= 0
        raw, aligned = floats(out / f'render-{name}-raw.wav'), floats(out / f'render-{name}.wav')
        assert raw[delay * 2:delay * 2 + len(aligned)] == aligned, 'reported PDC trimming mismatch'
        assert len(aligned) == clip['frames'] * 2
    record['outputs'] = outputs
    record['passed'] = result.returncode == 0 and record['plugin_unchanged']
    save()
    print(json.dumps({'out': str(out), 'passed': record['passed'], 'details': record['details'], 'outputs': outputs}, indent=2))
    return 0 if record['passed'] else 1

if __name__ == '__main__':
    raise SystemExit(main())
