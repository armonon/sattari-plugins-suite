#!/usr/bin/env python3
"""Run the registered R7 batch only after the four frozen native gates pass."""
from pathlib import Path
import datetime, hashlib, importlib.util, json, math, subprocess

q=Path(__file__).resolve().parent
root=q.parents[2]
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
read=lambda p:json.loads(p.read_text())
plan=read(q/'r7-listening-run-plan.json')
preflight=read(q/'r7-listening-preflight.json')
contracts=read(q/'r7-contract-preflight.json')
focused=read(q/'r7-contracts-arm64-focused/results.json')
assert {x['name'] for x in focused}==set(contracts['native_groups']['focused'])
assert all(x['exit_code']==0 and x['executable_unchanged'] for x in focused)
package=Path(preflight['package_manifest'])

def check_package():
    assert sha(package)==preflight['package_manifest_sha256']
    for item in read(package)['files']:
        p=(package.parent/item['path']).resolve()
        assert p.is_relative_to(package.parent.resolve())
        assert p.stat().st_size==item['bytes'] and sha(p)==item['sha256']

def check_inputs():
    for item in preflight['input_selection']:
        p=root/f"work/autopitch-10/corpus/Audio/vocadito_{item['track_id']}.wav"
        assert sha(p)==item['input_sha256']
    assert sha(q/'au-listening-probe-v11')==preflight['harness_sha256']
    assert sha(q/'au-listening-probe-v11.mm')==preflight['harness_source_sha256']

check_package();check_inputs()
for command in plan['render_commands']:
    assert not Path(command[command.index('--out')+1]).exists()
out=q/'r7-listening-batch-results.json'
assert not out.exists()
module_spec=importlib.util.spec_from_file_location('frozen_listening_runner',q/'run_listening_v11.py')
runner=importlib.util.module_from_spec(module_spec);module_spec.loader.exec_module(runner)
record={'started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'package_manifest_sha256':sha(package),'batch_runner_sha256':sha(Path(__file__)),
        'renderer_runner_sha256':sha(q/'run_listening_v11.py'),
        'focused_contract_results_sha256':sha(q/'r7-contracts-arm64-focused/results.json'),
        'status':'running','jobs':[],
        'scope':'Offline fixed-preset listening material. No listener verdict or live-host/device timing claim.'}
for command in plan['render_commands']:
    destination=Path(command[command.index('--out')+1])
    log=destination.parent/(destination.name+'-driver.log')
    print('START',destination.name,flush=True)
    with log.open('w') as stream:
        completed=subprocess.run(command,stdout=stream,stderr=subprocess.STDOUT)
    manifest=destination/'manifest.json';result=read(manifest)
    checks=[]
    if completed.returncode==0 and result['passed']:
        for filename,item in result['outputs'].items():
            p=destination/filename;samples=runner.floats(p)
            finite=all(math.isfinite(x) for x in samples)
            assert finite and len(samples)>0 and 0<max(map(abs,samples))<.999,p
            assert sha(p)==item['sha256']
            checks.append({'file':filename,'finite':finite,'samples':len(samples)})
    record['jobs'].append({'command':command,'exit_code':completed.returncode,
                           'passed':bool(completed.returncode==0 and result['passed'] and len(checks)==7),
                           'manifest':str(manifest),'manifest_sha256':sha(manifest),
                           'sample_checks':checks})
    out.write_text(json.dumps(record,indent=2)+'\n')
    print('PASS' if record['jobs'][-1]['passed'] else 'FAIL',destination.name,flush=True)
    if not record['jobs'][-1]['passed']:
        record['status']='failed';out.write_text(json.dumps(record,indent=2)+'\n');raise SystemExit(1)
    check_inputs()
check_package()
record.update(status='passed',finished_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
              package_and_inputs_unchanged=True)
out.write_text(json.dumps(record,indent=2)+'\n')
print('PASS all five registered clips, fifteen presets, thirty processed WAVs plus dry references',flush=True)
