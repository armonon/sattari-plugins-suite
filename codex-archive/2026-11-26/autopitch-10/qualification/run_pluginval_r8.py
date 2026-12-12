from pathlib import Path
import datetime, hashlib, json, os, subprocess, time

base = Path(__file__).resolve().parent
candidate = base.parent / 'candidate-r8'
manifest_path = candidate / 'manifest.json'
manifest_digest = hashlib.sha256(manifest_path.read_bytes()).hexdigest()
assert manifest_digest == '0a76e05c145800bf3a83da192e028c3f5ef704732bb34a45016b9bed40ad665c'
manifest = json.loads(manifest_path.read_text())
assert manifest['source_commit'] == '44c6810f4a0e67e5dc85a2f1c0409e05954ffc24'
bundle = candidate / 'bundles/VST3/Sattari Auto Pitch.vst3'
binary = bundle / 'Contents/MacOS/Sattari Auto Pitch'
validator = Path('/Applications/pluginval.app/Contents/MacOS/pluginval')
def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
def verify():
    assert sha(manifest_path) == manifest_digest
    for item in manifest['files']:
        assert sha(candidate / item['path']) == item['sha256'], item['path']
verify()
all_pass = True
for architecture in ['arm64', 'x86_64']:
    output = base / ('r8-pluginval-' + architecture)
    output.mkdir(exist_ok=False)
    command = ['/usr/bin/arch', '-' + architecture, str(validator), '--strictness-level', '10',
               '--random-seed', '20261126', '--timeout-ms', '180000', '--output-dir', str(output),
               '--validate', str(bundle)]
    environment = {key: value for key, value in os.environ.items() if not key.startswith('DYLD_') and key != 'LD_LIBRARY_PATH'}
    environment.update(AUTOPITCH_REQUIRE_BUNDLED_ONNX='1', SATTARI_SESSION_ID='autopitch-r8-pluginval-' + architecture)
    record = {'manifest_sha256': manifest_digest, 'command': command, 'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'source_commit': manifest['source_commit'], 'validator_sha256': sha(validator),
              'validator_version': 'pluginval 1.0.4', 'plugin_sha256': sha(binary),
              'scope': 'VST3 strictness10; functional validation under contention, not CPU or DAW qualification'}
    start = time.monotonic()
    with (output / 'run.log').open('w') as log:
        try:
            result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=900, env=environment)
            record['exit_code'] = result.returncode
        except subprocess.TimeoutExpired:
            record['exit_code'] = None
            record['timed_out'] = True
    record.update(elapsed_seconds=time.monotonic() - start, plugin_sha256_after=sha(binary))
    record['validator_sha256_after'] = sha(validator)
    record['passed'] = record['exit_code'] == 0 and record['plugin_sha256'] == record['plugin_sha256_after'] and record['validator_sha256'] == record['validator_sha256_after']
    verify()
    all_pass &= record['passed']
    (output / 'result.json').write_text(json.dumps(record, indent=2) + '\n')
    print(architecture, record['exit_code'], record['elapsed_seconds'], flush=True)
verify()
raise SystemExit(0 if all_pass else 1)
