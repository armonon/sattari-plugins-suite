from pathlib import Path
import json,subprocess,hashlib,zipfile
b=Path(__file__).resolve().parent;q=b/'qualification';stage=b/'staged-delivery'
def read(p):return json.loads(p.read_text())
def write(p,d):p.write_text(json.dumps(d,indent=2)+'\n')
stress=read(q/'candidate-r4-stress-paced-summary.json');quiet=read(q/'candidate-r4-quiet-paced-summary.json');follow=read(q/'candidate-r4-quiet-96k1024-summary.json')
assert stress['complete'] and stress['assertions']==161 and stress['failures']==0 and stress['all_package_binaries_unchanged']
assert quiet['complete'] and quiet['all_package_binaries_unchanged'] and follow['complete'] and follow['record_provenance']['unchanged_package_binary']
d=read(q/'final-metrics.json')
d['verification_rows'][5:] = [
 {'name':'Paced 30-minute five-instance health test','status':'PASS','detail':'Two hosts overlapped for 1,799.997 seconds: four profiles rendered serially on one thread; Transpose used another. All 161 health/duration checks pass; finite output, exact duplicated stereo and no unexpected zero blocks. Wall and CPU timing results remain separate.'},
 {'name':'Quiet timing and sustained callback budgets','status':'OPEN','detail':'Quiet 48 kHz pilots had no measured budget exceedances. At 96 kHz, Transpose exceeded CPU budgets at both 512 and 1024 frames. Paced 48 kHz stress recorded 31 four-profile batch and 11 Transpose wall-time exceedances, with no calling-thread CPU exceedances. This does not establish audio-device deadline safety.'}
]
d['performance_notes']=[
 'The three completed 120-minute audio runs are accelerated functional/endurance tests. Studio 44.1/48 kHz completed in 1,908.6/1,992.0 seconds; actual AU fixed −12 Transpose completed in 30m54.49s render-loop wall time. These are not two-hour DAW or audio-device sessions.',
 'The long Transpose run recorded 83 wall-budget exceedances (maximum 48.65 ms) under concurrent load, with zero calling-thread CPU-budget exceedances (maximum 4.660 ms at a 10.667 ms callback budget).',
 'Quiet 30-second pilots: at 48 kHz/512, the four-profile summed render had maximum wall/CPU times of 6.478/6.254 ms; Transpose had 8.829/8.755 ms. Neither recorded a measured budget exceedance. These short observations on one M4 are not a general hardware guarantee.',
 'At quiet 96 kHz/512, Transpose exceeded the 5.333 ms budget in 79 of 5,625 wall measurements (1.40%) and 72 CPU measurements. Wall p99/p99.9/max were 5.995/6.756/7.653 ms; CPU max was 7.250 ms. The separate 96 kHz/1024 pilot still exceeded actual callback budgets in 52 of 2,813 wall measurements (1.85%) and 49 CPU measurements (1.74%). Wall p99/p99.9/max were 11.139/12.424/13.255 ms; CPU max was 12.727 ms. There were 2,812 full callbacks with a 10.667 ms budget and one final 512-frame callback with a 5.333 ms budget. Increasing the buffer did not establish a reliable workaround. Output health and pitch remained correct.',
 'The two 30-minute paced 48 kHz hosts ran five instances across two render threads, overlapping for 1,799.997 seconds. Four-profile summed wall p99/p99.9/max were 4.622/6.157/47.618 ms, with 31 of 168,750 batches over budget. Transpose wall p99/p99.9/max were 6.068/7.127/45.193 ms, with 11 of 168,750 callbacks over budget. Neither had a calling-thread CPU-budget exceedance; CPU maxima were 6.718 and 10.280 ms respectively against 10.667 ms. The latter leaves little margin at the observed maximum.',
 'Timing measures AudioUnitRender duration, including the first callback. It excludes host wake-up scheduling error, analysis/automation outside that call and physical I/O deadlines. Calling-thread CPU excludes delegated/background work. Wall minus CPU includes scheduling, waits and delegation; it does not identify the cause of lateness. Team DSP/build jobs were stopped for quiet pilots; ordinary OS/apps background activity and thermal state were uncontrolled.'
]
d['complete']=True;d['evidence_records']=['candidate-r4-wrapper-summary.json','allocation/r4-final-summary.json','candidate-r4-stress-paced-summary.json','candidate-r4-quiet-paced-summary.json','candidate-r4-quiet-96k1024-summary.json','../recovery/transpose-timing-r4-summary.json'];write(q/'final-metrics.json',d)
scope=read(q/'release-scope.json');scope['limits'][0]='Quiet Transpose at 96 kHz exceeded callback CPU budgets at both 512 and 1024 frames on the tested M4; realtime operation at these points is not qualified.';write(q/'release-scope.json',scope)
state=read(b/'run-state.json');state.update(status='Recovery implementation and planned qualification completed; internal candidate with documented stereo and96k performance limits',active_sessions={},build_session_id=None)
state['remaining']=['Coordinated stereo epoch/phase rendering to close strict structure failures','96k Transpose CPU optimization and renewed timing qualification','Target DAW/device routing and real-vocal listening acceptance']
state['completed_evidence']+=['Paced30min5instances complete161/161health,overlap1799.997s;31+11wallbudgetexceedances,0callingthreadCPUexceedances','Quiet48kpilotsnoexceedances;quiet96k512and1024bothCPUbudgetfailurespreserved','Finalsourceclean815bf2a;Ninjarechecknowork;archiveextractionverified5897sourcefiles,18packagefiles,2bundle signatures']
state['limits']=['No installed plug-in replaced; no remote publication','Reconstructed source is not an exact October18 overlay recovery','120-minute audio tests,30-minute paced host-API tests and actual DAW/device/listening qualification are distinct']
state['open_quality_limits']=[x for x in state['open_quality_limits'] if 'pending' not in x.lower()]
state['open_quality_limits'].append('Quiet96kTranspose512and1024bothmisscallingthreadCPUbudgets;1024notaworkaround. No hardwaredeadlineor10/10claim.')
write(b/'run-state.json',state)
readme='''Sattari Auto Pitch — recovered internal candidate\n2026-11-26\n\nSource commit: 815bf2a5ed681387690f2d32a344b16ce5262e09\nUniversal AU and VST3 bundles include ONNX Runtime and notices.\nThe bundles have not been installed and use development signatures.\n\nKnown quality limits remain: Studio opposite-polarity cancellation residuals\nand isolated Ultra/Range near-cancellation grain-placement bursts.\nQuiet 96 kHz Transpose also exceeded callback CPU budgets at both 512 and\n1024 frames; increasing the buffer did not establish a realtime workaround.\nStrict failed probes and measured overruns are preserved in the evidence.\nThis is not a 10/10 release. DAW/device and listening acceptance remain open.\n\nRead AutoPitch-Recovery-Report.html and AutoPitch-Recovery-Evidence.zip\nfor the repairs, completed tests, exact hashes and remaining limitations.\n'''
(stage/'README.txt').write_text(readme)
subprocess.run(['/usr/bin/zip','-q','-u','AutoPitch-Recovered-AU-VST3.zip','README.txt'],cwd=stage,check=True)
with zipfile.ZipFile(stage/'AutoPitch-Recovered-AU-VST3.zip') as z:
 assert z.read('README.txt')==readme.encode()
 m=json.loads(z.read('candidate-r4/manifest.json'))
 for item in m['files']:assert hashlib.sha256(z.read('candidate-r4/'+item['path'])).hexdigest()==item['sha256'],item['path']
r=read(stage/'package-verification.json');r['outer_readme_sha256']=hashlib.sha256(readme.encode()).hexdigest();r['archive_rechecked_after_readme_update']=True;write(stage/'package-verification.json',r)
p=b/'assemble_delivery.py';s=p.read_text();s='\n'.join('  readme = '+repr(readme) if line.startswith('  readme = ') else line for line in s.splitlines())+'\n';s=s.replace("['assemble_delivery.py','make_report.py','dependency-recovery.json'", "['assemble_delivery.py','make_report.py','finalize_records.py','dependency-recovery.json'");p.write_text(s)
print('Final metrics, scope, state and outer archive README verified; tested binaries unchanged.')
