from pathlib import Path
import datetime, hashlib, json, subprocess, time

base = Path(__file__).resolve().parent
candidate = base.parent / 'candidate-r6'
manifest = json.loads((candidate / 'manifest.json').read_text())
bundle = candidate / 'bundles/VST3/Sattari Auto Pitch.vst3'
binary = bundle / 'Contents/MacOS/Sattari Auto Pitch'
validator = Path('/Applications/pluginval.app/Contents/MacOS/pluginval')
def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
def verify():
    for item in manifest['files']:
        assert sha(candidate / item['path']) == item['sha256'], item['path']
verify()
all_pass = True
for architecture in ['arm64', 'x86_64']:
    output = base / ('r6-pluginval-' + architecture)
    output.mkdir(exist_ok=False)
    command = ['/usr/bin/arch', '-' + architecture, str(validator), '--strictness-level', '10',
               '--random-seed', '20261126', '--timeout-ms', '180000', '--output-dir', str(output),
               '--validate', str(bundle)]
    record = {'command': command, 'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'source_commit': manifest['source_commit'], 'validator_sha256': sha(validator),
              'validator_version': 'pluginval 1.0.4', 'plugin_sha256': sha(binary),
              'scope': 'VST3 strictness10; functional validation under contention, not CPU or DAW qualification'}
    start = time.monotonic()
    with (output / 'run.log').open('w') as log:
        try:
            result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=900)
            record['exit_code'] = result.returncode
        except subprocess.TimeoutExpired:
            record['exit_code'] = None
            record['timed_out'] = True
    record.update(elapsed_seconds=time.monotonic() - start, plugin_sha256_after=sha(binary))
    record['passed'] = record['exit_code'] == 0 and record['plugin_sha256'] == record['plugin_sha256_after']
    all_pass &= record['passed']
    (output / 'result.json').write_text(json.dumps(record, indent=2) + '\n')
    print(architecture, record['exit_code'], record['elapsed_seconds'], flush=True)
verify()
raise SystemExit(0 if all_pass else 1)
