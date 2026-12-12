#!/usr/bin/env python3
"""Verify and aggregate 32 final R9 jobs per architecture, without rerunning tests."""
from pathlib import Path
import json
import re
import run_r9_remaining_contracts as identity

Q = Path(__file__).resolve().parent


def main():
    pre = json.loads((Q / 'r9-contract-preflight.json').read_text())
    expected = {row[0]: row[1] for row in pre['jobs']}
    assert len(expected) == 32
    evidence = {}
    architectures = {}
    for architecture, phases in [
        ('arm64', [('r9-native-focused-checkpoint.json', 'r9-contracts-arm64-focused'),
                   ('r9-native_remaining-checkpoint.json', 'r9-contracts-arm64')]),
        ('x86_64', [('r9-rosetta-checkpoint.json', 'r9-contracts-x86_64')]),
    ]:
        rows = []
        for checkpoint_name, folder in phases:
            path = Q / checkpoint_name
            checkpoint = json.loads(path.read_text())
            assert checkpoint['passed']
            evidence[str(path)] = identity.sha(path)
            for filename, digest in checkpoint['raw_files'].items():
                assert identity.sha(Path(filename)) == digest
                evidence[filename] = digest
            for record in checkpoint['jobs']:
                assert record['architecture'] == architecture
                assert record['exit_code'] == 0 and record['executable_unchanged']
                executable = expected[record['name']]
                digest = pre['binaries'][executable]['sha256']
                assert record['executable_sha256'] == record['executable_sha256_after'] == digest
                log = Q / folder / (record['name'] + '.log')
                rows.append({'name': record['name'], 'passed': True, 'exit_code': record['exit_code'],
                             'executable': executable, 'executable_sha256': digest,
                             'log': str(log), 'log_sha256': identity.sha(log),
                             'checkpoint': str(path), 'command': record['command']})
        folder = Q / ('r9-popup-' + architecture)
        popup_path = folder / 'manifest.json'
        popup = json.loads(popup_path.read_text())
        digest = pre['binaries']['AutoPitchPopupControlsContract']['sha256']
        assert popup['source_commit'] == pre['source_commit'] and popup['architecture'] == architecture
        assert popup['passed'] and popup['exit'] == 0 and popup['checks'] == 53 and popup['failures'] == 0
        assert popup['executable_unchanged'] and popup['executable_sha256'] == digest
        assert identity.sha(Path(popup['command'][2])) == digest
        log = folder / 'run.log'
        assert identity.sha(log) == popup['log_sha256']
        assert re.search(r'Popup controls: 53 checks, 0 failures', log.read_text())
        assert set(popup['captures']) == set(popup['visual_inspection']['images_inspected'])
        for name, record in popup['captures'].items():
            path = folder / 'captures' / name
            assert path.stat().st_size == record['bytes'] and identity.sha(path) == record['sha256']
            evidence[str(path)] = record['sha256']
        evidence[str(popup_path)] = identity.sha(popup_path)
        evidence[str(log)] = identity.sha(log)
        rows.append({'name': 'popup-controls', 'passed': True, 'exit_code': 0,
                     'checks': 53, 'executable': 'AutoPitchPopupControlsContract',
                     'executable_sha256': digest, 'log': str(log), 'log_sha256': identity.sha(log),
                     'checkpoint': str(popup_path), 'command': popup['command'],
                     'visual_inspection': popup['visual_inspection']})
        assert len(rows) == 32 and {row['name'] for row in rows} == set(expected)
        architectures[architecture] = {'expected_jobs': 32, 'completed_jobs': len(rows),
                                      'passed_jobs': 32, 'failed_jobs': 0,
                                      'jobs': sorted(rows, key=lambda row: row['name'])}
    final_identity = identity.verify(pre)
    assert final_identity['passed']
    result = {'completed_utc': identity.utc(), 'source_commit': pre['source_commit'],
              'package_manifest_sha256': pre['package_manifest_sha256'],
              'build_provenance_sha256': pre['build_provenance_sha256'],
              'preflight_sha256': identity.sha(Q / 'r9-contract-preflight.json'),
              'passed': True, 'total_jobs': 64, 'architectures': architectures,
              'final_identity': final_identity, 'evidence_sha256': evidence,
              'scope': '32 exact contract jobs per architecture: native focused10 plus remaining21 plus captured popup; Rosetta31 plus captured popup. No duplicate popup execution. NoHarm, package wrappers, CPU, corpus, listening and MainStage are separate evidence.',
              'limits': ['Contended functional runs; elapsed times are not deadline qualification.',
                         'Passing regression suites do not imply all pitch or perceptual cases are solved.']}
    identity.save_new(Q / 'r9-contract-postflight.json', result)
    ledger = {'completed_utc': result['completed_utc'], 'source_commit': pre['source_commit'],
              'passed': True, 'total_jobs': 64,
              'per_architecture': {arch: {k: v for k, v in item.items() if k != 'jobs'} for arch, item in architectures.items()},
              'postflight_path': str(Q / 'r9-contract-postflight.json'),
              'postflight_sha256': identity.sha(Q / 'r9-contract-postflight.json'),
              'scope': result['scope'], 'limits': result['limits']}
    identity.save_new(Q / 'r9-contract-ledger.json', ledger)
    print(json.dumps(ledger, indent=2))


if __name__ == '__main__':
    main()
