from pathlib import Path
import datetime,hashlib,json,subprocess,time
base=Path(__file__).resolve().parent
bundle=base.parent/'candidate-r4/bundles/VST3/Sattari Auto Pitch.vst3'
binary=bundle/'Contents/MacOS/Sattari Auto Pitch'
validator=Path('/Applications/pluginval.app/Contents/MacOS/pluginval')
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
allpass=True
for arch in ['arm64','x86_64']:
 out=base/('pluginval-r4-'+arch);out.mkdir(exist_ok=False)
 command=['/usr/bin/arch','-'+arch,str(validator),'--strictness-level','10','--random-seed','20261126','--timeout-ms','180000','--output-dir',str(out),'--validate',str(bundle)]
 record={'command':command,'started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'validator_sha256':sha(validator),'validator_version':'pluginval1.0.4','plugin_sha256':sha(binary),'scope':'VST3 wrapper strictness10; wall timing contended; no actual DAW/device claim'}
 start=time.monotonic()
 with (out/'run.log').open('w') as f:r=subprocess.run(command,stdout=f,stderr=subprocess.STDOUT,timeout=900)
 record.update(exit_code=r.returncode,elapsed_seconds=time.monotonic()-start,plugin_sha256_after=sha(binary));allpass &= r.returncode==0 and record['plugin_sha256']==record['plugin_sha256_after']
 (out/'result.json').write_text(json.dumps(record,indent=2)+'\n');print(arch,r.returncode,record['elapsed_seconds'],flush=True)
raise SystemExit(0 if allpass else 1)
