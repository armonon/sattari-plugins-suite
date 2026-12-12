#!/usr/bin/env python3
"""Assemble and verify an immutable, tested recovery checkout and its evidence."""
import argparse, gzip, hashlib, importlib.util, io, json, os, shutil, subprocess, tarfile, tempfile, zipfile
from pathlib import Path
p=argparse.ArgumentParser();p.add_argument('--candidate',required=True);p.add_argument('--output',type=Path,required=True);p.add_argument('--evidence-only',action='store_true');args=p.parse_args()
base=Path(__file__).resolve().parent;src=base/'source';candidate=base/args.candidate;out=args.output.resolve();out.mkdir(parents=True,exist_ok=True)
def run(*cmd):return subprocess.run(cmd,check=True,text=True,capture_output=True).stdout
def sha(path):
 h=hashlib.sha256()
 with path.open('rb') as f:
  for chunk in iter(lambda:f.read(1024*1024),b''):h.update(chunk)
 return h.hexdigest()
if run('git','-C',str(src),'status','--porcelain').strip():raise SystemExit('Source must be clean before delivery')
commit=run('git','-C',str(src),'rev-parse','HEAD').strip();package=json.loads((candidate/'manifest.json').read_text())
if package['source_commit']!=commit or package['source_diff_sha256']!=hashlib.sha256(b'').hexdigest():raise SystemExit('Package does not identify the clean delivered source commit')
for item in package['files']:
 if sha(candidate/item['path'])!=item['sha256']:raise SystemExit('Candidate changed: '+item['path'])
files=[]
for name in run('git','-C',str(src),'ls-files','-z').split('\0'):
 if not name:continue
 path=src/name
 if path.is_symlink():kind='symlink';digest=hashlib.sha256(os.readlink(path).encode()).hexdigest()
 elif path.is_file():kind='file';digest=sha(path)
 else:raise SystemExit('Unmaterialized tracked path: '+name)
 files.append({'path':name,'type':kind,'sha256':digest})
inventory={'source_commit':commit,'files':files,'scope':'Complete tracked source snapshot. Exact historical October18 source was not recovered; see recovery evidence.'}
archive=out/'AutoPitch-Recovered-Source.tar.gz'
pluginzip=out/'AutoPitch-Recovered-AU-VST3.zip'
if not args.evidence_only:
 if archive.exists():raise SystemExit('Refusing to overwrite '+str(archive))
 with tempfile.TemporaryDirectory(prefix='delivery-',dir=base) as temp:
  temp=Path(temp);raw=temp/'source.tar'
  with raw.open('wb') as f:subprocess.run(['git','-C',str(src),'archive','--format=tar','--prefix=auto-pitch-recovered-source/',commit],check=True,stdout=f)
  data=(json.dumps(inventory,indent=2)+'\n').encode()
  with tarfile.open(raw,'a') as t:
   info=tarfile.TarInfo('auto-pitch-recovered-source/RECOVERY_SOURCE_MANIFEST.json');info.size=len(data);info.mode=0o644;info.mtime=0;t.addfile(info,io.BytesIO(data))
  with raw.open('rb') as a,gzip.open(archive,'wb',compresslevel=6) as b:shutil.copyfileobj(a,b)
  with tarfile.open(archive) as t:t.extractall(temp/'verify')
  verified=temp/'verify/auto-pitch-recovered-source'
  spec=importlib.util.spec_from_file_location('packager',verified/'scripts/package_autopitch_recovery.py');m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
  identity=m.source_identity(verified)
  if identity['source_snapshot_verified_files']!=len(files):raise SystemExit('Incomplete source inventory verification')
  (out/'source-verification.json').write_text(json.dumps(identity,indent=2)+'\n')
 pluginzip=out/'AutoPitch-Recovered-AU-VST3.zip'
 if pluginzip.exists():raise SystemExit('Refusing to overwrite '+str(pluginzip))
 run('/usr/bin/ditto','-c','-k','--sequesterRsrc','--keepParent',str(candidate),str(pluginzip))
 with zipfile.ZipFile(pluginzip,'a',compression=zipfile.ZIP_DEFLATED) as z:
  readme = 'Sattari Auto Pitch — recovered internal candidate\n2026-11-26\n\nSource commit: 815bf2a5ed681387690f2d32a344b16ce5262e09\nUniversal AU and VST3 bundles include ONNX Runtime and notices.\nThe bundles have not been installed and use development signatures.\n\nKnown quality limits remain: Studio opposite-polarity cancellation residuals\nand isolated Ultra/Range near-cancellation grain-placement bursts.\nQuiet 96 kHz Transpose also exceeded callback CPU budgets at both 512 and\n1024 frames; increasing the buffer did not establish a realtime workaround.\nStrict failed probes and measured overruns are preserved in the evidence.\nThis is not a 10/10 release. DAW/device and listening acceptance remain open.\n\nRead AutoPitch-Recovery-Report.html and AutoPitch-Recovery-Evidence.zip\nfor the repairs, completed tests, exact hashes and remaining limitations.\n'
  z.writestr('README.txt',readme)
 (out/'README.txt').write_text(readme)
evidence=out/'AutoPitch-Recovery-Evidence.zip'
allowed={'.json','.log','.txt','.csv','.py','.cpp','.c','.h','.hpp','.mm','.sh','.patch'}
entries=[]
with zipfile.ZipFile(evidence,'x',compression=zipfile.ZIP_DEFLATED,compresslevel=6) as z:
 for folder in ['qualification','recovery']:
  for path in sorted((base/folder).rglob('*')):
   rel=path.relative_to(base)
   if not path.is_file() or path.suffix not in allowed:continue
   if any(s in rel.parts for s in ['local-audio','before-experiment','alignment-experiment','hop-experiment','__pycache__']):continue
   z.write(path,str(rel));entries.append({'path':str(rel),'sha256':sha(path),'bytes':path.stat().st_size})
 for name in ['assemble_delivery.py','make_report.py','finalize_records.py','dependency-recovery.json','original-candidate-manifest.json','run-state.json','configure.log','build.log','configure-r3.log','build-r3.log','build-r4.log','package-r4.log']:
  path=base/name
  if path.is_file():z.write(path,name);entries.append({'path':name,'sha256':sha(path),'bytes':path.stat().st_size})
 z.writestr('evidence-inventory.json',json.dumps({'source_commit':commit,'files':entries},indent=2)+'\n')
print(json.dumps({'source_commit':commit,'verified_source_files':len(files),'evidence_files':len(entries),'archives':[{ 'file':str(x),'bytes':x.stat().st_size,'sha256':sha(x)} for x in [archive,pluginzip,evidence]]},indent=2))
