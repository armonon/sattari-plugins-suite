#!/usr/bin/env python3
"""Require exact same-architecture PCM and declared-latency parity, without fitting."""
from pathlib import Path
import argparse
import array
import hashlib
import json
import math
import re
import struct

BASELINE_SOURCE = '44c6810f4a0e67e5dc85a2f1c0409e05954ffc24'
CANDIDATE_SOURCE = 'b2fc838797c05e42b11cc6bf9c7c6e203228bba2'


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def read_pcm(path):
    data = Path(path).read_bytes()
    assert data[:4] == b'RIFF' and data[8:12] == b'WAVE', 'not a RIFF WAV'
    pos, fmt, payload = 12, None, None
    while pos + 8 <= len(data):
        tag, size = struct.unpack_from('<4sI', data, pos)
        begin = pos + 8
        assert begin + size <= len(data), 'truncated WAV chunk'
        if tag == b'fmt ':
            assert fmt is None and size >= 16
            fmt = struct.unpack_from('<HHIIHH', data, begin)
        if tag == b'data':
            assert payload is None, 'duplicate PCM payload'
            payload = data[begin:begin + size]
        pos = begin + size + size % 2
    assert fmt and fmt[0:3] == (3, 2, 48000) and fmt[4:] == (8, 32), 'expected stereo48k float32'
    assert payload and len(payload) % 8 == 0
    values = array.array('f')
    values.frombytes(payload)
    assert all(math.isfinite(v) for v in values), 'nonfinite PCM'
    return fmt, payload, values


def compare_pair(left, right, latency_left, latency_right):
    fa, pa, a = read_pcm(left)
    fb, pb, b = read_pcm(right)
    same_shape = fa == fb and len(a) == len(b)
    record = {
        'format_and_frame_count_equal': same_shape,
        'frames_baseline': len(a) // 2,
        'frames_candidate': len(b) // 2,
        'pcm_sha256_baseline': hashlib.sha256(pa).hexdigest(),
        'pcm_sha256_candidate': hashlib.sha256(pb).hexdigest(),
        'pcm_bytes_equal': pa == pb,
        'latency_baseline_samples': latency_left,
        'latency_candidate_samples': latency_right,
        'latency_equal': latency_left == latency_right,
    }
    if same_shape:
        maximum, squared, different_bits, first = 0., 0., 0, None
        for i, (x, y) in enumerate(zip(a, b)):
            delta = abs(x - y)
            maximum = max(maximum, delta)
            squared += delta * delta
            if pa[i * 4:i * 4 + 4] != pb[i * 4:i * 4 + 4]:
                different_bits += 1
                if first is None:
                    first = {'frame': i // 2, 'channel': i % 2, 'baseline': x, 'candidate': y}
        record.update(max_abs_difference=maximum, rms_difference=math.sqrt(squared / len(a)),
                      different_float_bit_patterns=different_bits, first_difference=first)
    record['passed'] = same_shape and pa == pb and latency_left == latency_right
    return record


def load_run(folder, expected_source):
    summary = json.loads((folder / 'summary.json').read_text())
    assert summary['complete'] and summary['passed'] and summary['checks'] == 24 and summary['failures'] == 0
    assert summary['source_commit'] == expected_source
    package = Path(summary['candidate'])
    assert sha(package / 'manifest.json') == summary['manifest_sha256']
    manifest = json.loads((package / 'manifest.json').read_text())
    assert manifest['source_commit'] == expected_source
    for row in manifest['files']:
        file = (package / row['path']).resolve()
        assert package.resolve() in file.parents and file.stat().st_size == row['bytes'] and sha(file) == row['sha256']
    packaged_au_sha = sha(package / 'bundles/AU/Sattari Auto Pitch.component/Contents/MacOS/Sattari Auto Pitch')
    jobs = {row['name']: row for row in summary['results']}
    assert set(jobs) == {'au-file-01', 'au-file-02'}
    for name, row in jobs.items():
        assert row['passed'] and row['mode'] == 'file' and row['checks'] == 12
        assert row['plugin_sha256_before'] == row['plugin_sha256_after'] == packaged_au_sha, 'executed AU does not match package'
        assert row['input_sha256'] == row['input_sha256_after'] == sha(row['input'])
        matches = re.findall(r'^LOCAL_AUDIO_RENDER profile=(\d+) latency=(\d+) ',
                             (folder / (name + '.log')).read_text(), re.MULTILINE)
        assert len(matches) == 4 and {int(p) for p, _ in matches} == set(range(4))
        row['latencies'] = {int(p): int(v) for p, v in matches}
        assert set(row['outputs']) == {f'local-audio/{name}-profile{p}.wav' for p in range(4)}, 'validated output paths differ from compared paths'
        for relative, output in row['outputs'].items():
            file = (folder / relative).resolve()
            assert folder.resolve() in file.parents
            assert file.stat().st_size == output['bytes'] and sha(file) == output['sha256']
    return summary, jobs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, required=True)
    parser.add_argument('--candidate', type=Path, required=True)
    parser.add_argument('--canonical-manifest', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    assert not args.out.exists(), 'output must be new'
    sa, ar = load_run(args.baseline, BASELINE_SOURCE)
    sb, br = load_run(args.candidate, CANDIDATE_SOURCE)
    assert sa['architecture'] == sb['architecture']
    canonical = json.loads(args.canonical_manifest.read_text())
    clips = canonical['clips']
    assert [c['clip'] for c in clips] == [2, 28]
    records = []
    for index, clip in enumerate(clips, 1):
        job = f'au-file-{index:02d}'
        a, b = ar[job], br[job]
        assert a['input_sha256'] == b['input_sha256'] == clip['canonical_sha256']
        assert Path(a['input']).resolve() == Path(b['input']).resolve() == Path(clip['canonical']).resolve()
        assert a['harness_sha256'] == b['harness_sha256'] == '00815c92000840d24d4376cdaa274096682a75afe4bc8f29477bda11a61be8b9'
        for profile in range(4):
            relative = f'local-audio/{job}-profile{profile}.wav'
            result = compare_pair(args.baseline / relative, args.candidate / relative,
                                  a['latencies'][profile], b['latencies'][profile])
            result.update(clip=clip['clip'], profile=profile, baseline_output=relative,
                          candidate_output=relative, canonical_input_sha256=clip['canonical_sha256'])
            records.append(result)
    result = {
        'architecture': sa['architecture'], 'baseline_source': BASELINE_SOURCE,
        'candidate_source': CANDIDATE_SOURCE,
        'baseline_manifest_sha256': sa['manifest_sha256'],
        'candidate_manifest_sha256': sb['manifest_sha256'],
        'canonical_manifest_sha256': sha(args.canonical_manifest),
        'comparison_count': len(records), 'passed': all(r['passed'] for r in records),
        'scope': 'Exact R8-to-R9 same-architecture raw float32 PCM, geometry and reported AU latency. '
                 'No fitted lag, gain, tolerance, excerpt selection or perceptual-equivalence claim. '
                 'Functional runs may be contended; no performance acceptance is inferred.',
        'comparisons': records,
    }
    args.out.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({k: v for k, v in result.items() if k != 'comparisons'}, indent=2))
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
