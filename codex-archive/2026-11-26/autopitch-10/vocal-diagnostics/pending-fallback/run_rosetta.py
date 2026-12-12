from pathlib import Path
import sys,subprocess,json,time,hashlib
b=Path(__file__).resolve().parent;name=sys.argv[1];assert name in ['hold_prior','supported_first'];d=b/name
record=json.loads((d/'run-record.json').read_text())
for test in ['actual','development','generalization']:
 binary=d/test;args=['/usr/bin/arch','-x86_64',str(binary)]
 if test=='actual':args.append(str(d/'actual-x86_64.csv'))
 start=time.monotonic()
 with (d/(test+'-x86_64.log')).open('w') as f:r=subprocess.run(args,stdout=f,stderr=subprocess.STDOUT)
 row={'name':test,'architecture':'x86_64','exit_code':r.returncode,'elapsed_seconds_functional_contended':time.monotonic()-start,'binary_sha256':hashlib.sha256(binary.read_bytes()).hexdigest()};record['runs'].append(row)
 (d/'run-record.json').write_text(json.dumps(record,indent=2)+'\n');print(json.dumps(row),flush=True)
