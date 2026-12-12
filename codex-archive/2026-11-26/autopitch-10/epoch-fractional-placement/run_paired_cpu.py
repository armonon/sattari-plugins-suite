from pathlib import Path
import subprocess,time,json,re,hashlib,datetime
p=Path(__file__).resolve().parent
out=p/'paired-cpu';out.mkdir(exist_ok=False)
result={'started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'scope':'Coordinated quiet paired standalone Live engine contract, same unchanged fixture on baseline/candidate. Supplementary cost evidence, not an actual AU/device deadline guarantee. Rosetta thread-clock observations are reported separately from wall time.','runs':[]}
for arch in ['arm64','x86_64']:
 for repeat,order in enumerate([['baseline','candidate'],['candidate','baseline']],1):
  for variant in order:
   binary=p/('live-contract-r8-baseline' if variant=='baseline' else 'live-contract-gather32');log=out/f'{arch}-{repeat}-{variant}.log';digest=hashlib.sha256(binary.read_bytes()).hexdigest();start=time.monotonic()
   with log.open('w') as f:r=subprocess.run(['/usr/bin/arch','-'+arch,str(binary)],stdout=f,stderr=subprocess.STDOUT)
   text=log.read_text();cpu=[l for l in text.splitlines() if l.startswith('thread CPU')];row={'architecture':arch,'repeat':repeat,'variant':variant,'exit_code':r.returncode,'elapsed_seconds':time.monotonic()-start,'executable_sha256':digest,'executable_unchanged':hashlib.sha256(binary.read_bytes()).hexdigest()==digest,'cpu_line':cpu[-1] if cpu else None}
   if cpu:
    m=re.search(r'mean ([\d.]+) ms.*p95 ([\d.]+) ms.*p99 ([\d.]+) ms.*max ([\d.]+) ms; wall max ([\d.]+) ms',cpu[-1]);assert m;row.update(dict(zip(['mean_ms','p95_ms','p99_ms','max_thread_ms','max_wall_ms'],map(float,m.groups()))))
   result['runs'].append(row);(out/'results.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(row),flush=True)
result['complete']=True;result['passed']=all(r['exit_code']==0 and r['executable_unchanged'] and r['cpu_line'] for r in result['runs']);(out/'results.json').write_text(json.dumps(result,indent=2)+'\n')
raise SystemExit(0 if result['passed'] else 1)
