#!/usr/bin/env python3
import datetime,hashlib,json,os,pathlib,subprocess
root=pathlib.Path(__file__).resolve().parent
candidate=root.parent/'candidate-r5/bundles/AU/Sattari Auto Pitch.component'
installed=pathlib.Path.home()/'Library/Audio/Plug-Ins/Components/Sattari Auto Pitch.component'
backup=root/'original-installed'/'Sattari Auto Pitch.component'
stage=installed.parent/'.autopitch-r5-staging'
record=root/'installation.json'
def inventory(base):
    return {str(p.relative_to(base)): {'symlink':os.readlink(p)} if p.is_symlink() else {'bytes':p.stat().st_size,'sha256':hashlib.sha256(p.read_bytes()).hexdigest()} for p in sorted(base.rglob('*')) if p.is_file() or p.is_symlink()}
if record.exists() or backup.exists() or stage.exists(): raise SystemExit('Existing installation transaction; refusing to overwrite')
if not installed.is_dir(): raise SystemExit('Original installation missing')
backup.parent.mkdir(exist_ok=False)
if backup.parent.stat().st_dev != installed.parent.stat().st_dev: raise SystemExit('Backup must be on same filesystem for atomic rename')
before=inventory(installed); expected=inventory(candidate)
subprocess.run(['/usr/bin/ditto',str(candidate),str(stage)],check=True)
if inventory(stage)!=expected: raise SystemExit('Staged candidate differs')
subprocess.run(['/usr/bin/codesign','--verify','--deep','--strict',str(stage)],check=True)
data={'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'status':'prepared','original':str(installed),'backup':str(backup),'candidate':str(candidate),'original_inventory':before,'candidate_inventory':expected,'scope':'temporary MainStage qualification; restore original after test'}
record.write_text(json.dumps(data,indent=2)+'\n')
installed.rename(backup)
try: stage.rename(installed)
except BaseException:
    backup.rename(installed)
    raise
assert inventory(backup)==before and inventory(installed)==expected
data['status']='candidate installed; original preserved'; record.write_text(json.dumps(data,indent=2)+'\n')
print(json.dumps({'status':data['status'],'original':str(installed),'backup':str(backup),'candidate_binary_sha256':expected['Contents/MacOS/Sattari Auto Pitch']['sha256']},indent=2))
