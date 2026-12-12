from pathlib import Path
import argparse,subprocess,time,hashlib,json,os
base=Path(__file__).resolve().parent
p=argparse.ArgumentParser();p.add_argument('format',choices=['au','vst3']);p.add_argument('arch',choices=['arm64','x86_64']);p.add_argument('mode');p.add_argument('--candidate',default='candidate-r1');p.add_argument('--fixture',type=int);p.add_argument('--duration',type=float);p.add_argument('--rate',type=int,choices=[44100,48000,96000]);p.add_argument('--qos',choices=['default','user-interactive']);args=p.parse_args()
candidate=base.parent/args.candidate
bundle=candidate/'bundles'/('AU/Sattari Auto Pitch.component' if args.format=='au' else 'VST3/Sattari Auto Pitch.vst3')
harness=base/('au-recovery-probe-final-v8' if args.format=='au' else 'vst3-recovery-probe')
name=f'{args.candidate}-{args.format}-{args.arch}-{args.mode}'
command=['/usr/bin/arch','-'+args.arch,str(harness),str(bundle)]
if args.format=='au' or args.mode!='quick':command.append(args.mode)
if args.mode in ('soak','accelerated','transpose-soak','transpose-accelerated','transpose-fixed-soak','transpose-fixed-accelerated'):
 if args.format!='au' or args.duration is None or not 1<=args.duration<=86400:p.error('AU soak/accelerated requires --duration from 1 to 86400 seconds')
 command.append(str(args.duration));name+=f'-{args.duration:g}s'
elif args.duration is not None:p.error('--duration is only valid for soak/accelerated')
if args.rate is not None:
 if not args.mode.startswith('transpose-'):p.error('--rate is only valid for transpose soak modes')
 command.append(str(args.rate));name+=f'-{args.rate}Hz'
if args.qos is not None:
 if not(args.mode.startswith('transpose-') or args.mode in ['soak','accelerated']):p.error('--qos is only valid for soak/accelerated modes')
 name+='-qos-'+args.qos
if args.mode=='file':
 assert args.format=='au' and args.fixture is not None
 manifest=json.loads((base/'local-vocal-manifest.json').read_text());fixture=manifest['fixtures'][args.fixture-1]
 name+=f'-{args.fixture:02d}'
 dest=base/'local-audio'/args.candidate/args.arch;dest.mkdir(exist_ok=True,parents=True)
 command.extend([fixture['path'],str(dest/fixture['id'])])
log=base/(name+'.log');record=base/(name+'.json');exe=bundle/'Contents/MacOS/Sattari Auto Pitch'
def sha(x):return hashlib.sha256(x.read_bytes()).hexdigest()
data={'command':command,'candidate':str(candidate),'package_manifest_sha256':sha(candidate/'manifest.json'),'plugin_sha256_before':sha(exe),'harness_sha256':sha(harness),'scope':'Actual wrapper hostAPI; not DAW/device or listening acceptance. Timings are contended unless independently stated.','started':time.time()}
if args.duration is not None:data['requested_audio_seconds_per_profile']=args.duration
env=dict(os.environ)
for k in list(env):
 if k.startswith('DYLD_') or k=='LD_LIBRARY_PATH':env.pop(k)
env['AUTOPITCH_HOST_QOS']=args.qos or 'default';env['AUTOPITCH_REQUIRE_BUNDLED_ONNX']='1';env['SATTARI_SESSION_ID']='autopitch-qualification-'+name
with log.open('w')as out:
 result=subprocess.run(command,stdout=out,stderr=subprocess.STDOUT,env=env,timeout=max(3600,(args.duration or 0)*4+600))
data.update(exit_code=result.returncode,elapsed_seconds=time.time()-data['started'],plugin_sha256_after=sha(exe));data['unchanged_package_binary']=data['plugin_sha256_before']==data['plugin_sha256_after'];data['summary']=[l for l in log.read_text(errors='replace').splitlines()if l.startswith(('SUMMARY','ERROR','FAIL'))]
record.write_text(json.dumps(data,indent=2)+'\n');print(json.dumps({'record':str(record),'exit_code':result.returncode,'elapsed_seconds':data['elapsed_seconds'],'summary':data['summary']}));raise SystemExit(result.returncode)
