"""The single frozen R4 native96k/1024 quiet follow-up, separate from v8 runs."""
from pathlib import Path
import os,json,time,subprocess,hashlib
b=Path(__file__).resolve().parent;candidate=b.parent/'candidate-r4';bundle=candidate/'bundles/AU/Sattari Auto Pitch.component';plugin=bundle/'Contents/MacOS/Sattari Auto Pitch';harness=b/'au-recovery-probe-v9-transpose1024';source=b/'au-recovery-probe-v9-transpose1024.mm';stem='candidate-r4-au-arm64-transpose-soak-v9-30s-96000Hz-block1024-qos-user-interactive'
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
command=['/usr/bin/arch','-arm64',str(harness),str(bundle),'transpose-soak','30','96000']
env=dict(os.environ)
for k in list(env):
 if k.startswith('DYLD_') or k=='LD_LIBRARY_PATH':env.pop(k)
env.update(AUTOPITCH_HOST_QOS='user-interactive',AUTOPITCH_REQUIRE_BUNDLED_ONNX='1',SATTARI_SESSION_ID='autopitch-qualification-'+stem)
record={'command':command,'candidate':str(candidate),'package_manifest_sha256':sha(candidate/'manifest.json'),'plugin_sha256_before':sha(plugin),'harness_source_sha256':sha(source),'harness_sha256':sha(harness),'host_block_frames':1024,'requested_audio_seconds':30,'scope':'One quiet native actual-AU96k/1024 Transpose pilot; team DSP/build jobs finished; OS/apps background activity uncontrolled. AudioUnitRender durations, not device deadline or DAW certification. No discarded plugin prerender.','started':time.time()}
with (b/(stem+'.log')).open('w') as out:r=subprocess.run(command,stdout=out,stderr=subprocess.STDOUT,env=env,timeout=180)
record.update(exit_code=r.returncode,elapsed_seconds=time.time()-record['started'],plugin_sha256_after=sha(plugin));record['unchanged_package_binary']=record['plugin_sha256_before']==record['plugin_sha256_after'];record['summary']=[x for x in (b/(stem+'.log')).read_text().splitlines() if x.startswith(('SUMMARY','FAIL','ERROR'))]
(b/(stem+'.json')).write_text(json.dumps(record,indent=2)+'\n');print(json.dumps(record,indent=2));raise SystemExit(r.returncode)
