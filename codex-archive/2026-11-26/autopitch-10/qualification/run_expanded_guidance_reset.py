#!/usr/bin/env python3
"""Scratch-only baseline/patch test. Never writes the source or shared build."""
from pathlib import Path
import argparse, datetime, hashlib, json, shutil, subprocess, struct

root=Path(__file__).resolve().parents[3]
base=root/'work/autopitch-10/qualification'
parser=argparse.ArgumentParser()
parser.add_argument('--source',type=Path,default=base/'vendor_guidance_reset_contract.cpp')
parser.add_argument('--out',type=Path,required=True)
args=parser.parse_args()
out=args.out.resolve()
out.mkdir(exist_ok=False)
source=args.source.resolve()
vendor=root/'work/autopitch-recovery/source/third_party/rubberband'
archive=root/'work/autopitch-recovery/build/libsattari_rubberband.a'
after=root/'work/autopitch-10/r7-reset-patch/R3Stretcher.after.h'
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
record={'started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'source_sha256':sha(source),'source_path':str(source),'runner_sha256':sha(Path(__file__)),
        'frozen_vendor_archive_sha256':sha(archive),
        'frozen_vendor_header_sha256':sha(vendor/'src/finer/R3Stretcher.h'),
        'patch_header_sha256':sha(after),'runs':{},'scope':'Contended native correctness; exact reset-history equality. First-output comparison is independent of test pass/fail.'}
scratch=out/'rubberband'
shutil.copy2(source,out/source.name)
shutil.copytree(vendor,scratch)
shutil.copy2(after,scratch/'src/finer/R3Stretcher.h')
common=['/usr/bin/c++','-O3','-DNDEBUG','-std=gnu++17','-arch','arm64','-mmacosx-version-min=13.3']
commands={
 'baseline':common+[f'-I{vendor}',str(source),str(archive),'-framework','Accelerate','-o',str(out/'baseline')],
 'patched':common+[f'-I{scratch}',str(scratch/'single/RubberBandSingle.cpp'),str(source),'-framework','Accelerate','-o',str(out/'patched')]
}
for name,command in commands.items():
    print('COMPILE',name,flush=True)
    with (out/f'{name}-compile.log').open('w') as log:
        result=subprocess.run(command,stdout=log,stderr=subprocess.STDOUT)
    run={'compile':command,'compile_exit':result.returncode}
    record['runs'][name]=run
    if result.returncode: raise RuntimeError(f'{name} compile failed')
    print('RUN',name,flush=True)
    args=[str(out/name),str(out/f'{name}-fresh.pcm')]
    with (out/f'{name}-run.log').open('w') as log:
        result=subprocess.run(args,stdout=log,stderr=subprocess.STDOUT)
    run.update(run=args,run_exit=result.returncode,binary_sha256=sha(out/name),
               fresh_pcm_sha256=sha(out/f'{name}-fresh.pcm'))
    lines=(out/f'{name}-run.log').read_text().splitlines()
    run['summary']=next(x for x in lines if x.startswith('SUMMARY'))
    run['failed_rows']=[x for x in lines if x.startswith('FAIL')]
    print(run['summary'],flush=True)
    (out/'manifest.json').write_text(json.dumps(record,indent=2)+'\n')

def records(path):
    with path.open('rb') as f:
        while header:=f.read(32):
            values=struct.unpack('=8I',header)
            data=f.read(values[2]*values[7]*4)
            if len(data)!=values[2]*values[7]*4: raise ValueError('truncated PCM')
            yield values,data

a=list(records(out/'baseline-fresh.pcm')); b=list(records(out/'patched-fresh.pcm'))
first=[]
for (ha,da),(hb,db) in zip(a,b):
    first.append({'header':ha,'headers_equal':ha==hb,'samples':len(da)//4,
                  'pcm_bit_exact':da==db,'baseline_sha256':hashlib.sha256(da).hexdigest(),
                  'patched_sha256':hashlib.sha256(db).hexdigest()})
record['first_output_comparison']={'records':len(a),'counts_equal':len(a)==len(b),
    'all_bit_exact':len(a)==len(b) and all(x['headers_equal'] and x['pcm_bit_exact'] for x in first),
    'rows':first}
record['frozen_vendor_archive_unchanged']=sha(archive)==record['frozen_vendor_archive_sha256']
record['frozen_vendor_header_unchanged']=sha(vendor/'src/finer/R3Stretcher.h')==record['frozen_vendor_header_sha256']
record['finished_utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
(out/'manifest.json').write_text(json.dumps(record,indent=2)+'\n')
print('FIRST OUTPUT',record['first_output_comparison']['all_bit_exact'],'records',len(a),flush=True)
