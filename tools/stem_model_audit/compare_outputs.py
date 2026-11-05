#!/usr/bin/env python3
"""Compare canonical little-endian float32 spectral dumps; not an audio-quality test."""
import argparse
from array import array
import hashlib
import json
import math
from pathlib import Path
import sys

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('reference', type=Path)
p.add_argument('candidate', type=Path)
p.add_argument('--values-per-source', type=int, required=True)
p.add_argument('--sources', nargs='+', default=['drums', 'bass', 'other', 'vocals'])
p.add_argument('--output', type=Path, required=True)
a = p.parse_args()
if a.values_per_source <= 0 or not a.sources:
    p.error('Positive source size and at least one source are required.')
expected = a.values_per_source * len(a.sources) * 4
if any(not path.is_file() or path.stat().st_size != expected for path in (a.reference, a.candidate)):
    p.error(f'Both dumps must contain exactly {expected} bytes.')
if array('f').itemsize != 4:
    p.error('Requires 32-bit array floats.')

def identity(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for block in iter(lambda: f.read(1024 * 1024), b''):
            h.update(block)
    return {'name': path.name, 'bytes': path.stat().st_size, 'sha256': h.hexdigest()}

def metrics(count, ref_energy, candidate_energy, error_energy, dot, maximum):
    return {
        'values': count, 'reference_rms': math.sqrt(ref_energy / count),
        'candidate_rms': math.sqrt(candidate_energy / count),
        'difference_rms': math.sqrt(error_energy / count), 'max_absolute_difference': maximum,
        'relative_l2_error': math.sqrt(error_energy / ref_energy) if ref_energy else None,
        'reference_to_error_db': 10 * math.log10(ref_energy / error_energy) if ref_energy and error_energy else None,
        'cosine_similarity': dot / math.sqrt(ref_energy * candidate_energy) if ref_energy and candidate_energy else None,
    }

result = {'schema': 'StemDeck.spectral-parity.v1', 'reference': identity(a.reference),
          'candidate': identity(a.candidate),
          'scope': 'Single deterministic synthetic spectral input, seed1729, same input rounded to float16. '
                   'Compares converted CoreML to converted ONNX, not either to original PyTorch. '
                   'Not SDR, musical quality, original-checkpoint parity or an iPhone measurement.',
          'source_metrics': {}}
totals = [0., 0., 0., 0.]
maximum_all = 0.
with a.reference.open('rb') as ref_file, a.candidate.open('rb') as candidate_file:
    for source in a.sources:
        remaining = a.values_per_source
        ref_energy = candidate_energy = error_energy = dot = maximum = 0.
        while remaining:
            count = min(65536, remaining)
            ref = array('f'); ref.frombytes(ref_file.read(count * 4))
            candidate = array('f'); candidate.frombytes(candidate_file.read(count * 4))
            if sys.byteorder != 'little':
                ref.byteswap(); candidate.byteswap()
            for x, y in zip(ref, candidate):
                if not math.isfinite(x) or not math.isfinite(y):
                    raise ValueError('Non-finite output in dump')
                error = x - y
                ref_energy += x * x; candidate_energy += y * y
                error_energy += error * error; dot += x * y
                maximum = max(maximum, abs(error))
            remaining -= count
        result['source_metrics'][source] = metrics(a.values_per_source, ref_energy, candidate_energy, error_energy, dot, maximum)
        for i, value in enumerate((ref_energy, candidate_energy, error_energy, dot)):
            totals[i] += value
        maximum_all = max(maximum_all, maximum)
result['aggregate'] = metrics(a.values_per_source * len(a.sources), *totals, maximum_all)
a.output.parent.mkdir(parents=True, exist_ok=True)
a.output.write_text(json.dumps(result, indent=2, allow_nan=False) + '\n')
print(json.dumps(result['aggregate'], allow_nan=False))
