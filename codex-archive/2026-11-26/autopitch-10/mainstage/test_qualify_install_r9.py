#!/usr/bin/env python3
"""Recovery controls using ONLY synthetic bundles under TemporaryDirectory."""
from pathlib import Path
import hashlib,importlib.util,json,shutil,tempfile
HERE=Path(__file__).resolve().parent
spec=importlib.util.spec_from_file_location('installer_under_test',HERE/'qualify_install_r9.py')
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
checks=[]

def setup(root,states,status='staging verified; preparing original backup'):
 m.ROOT=root;m.CANDIDATE=root/'candidate-r9';m.INSTALLED=root/'Components'/m.NAME;m.TX=root/'transaction';m.BACKUP=m.TX/'original'/m.NAME;m.TESTED=m.TX/'tested'/m.NAME;m.STAGE=m.INSTALLED.parent/'.staging';m.RECORD=m.TX/'transaction.json'
 m.INSTALLED.parent.mkdir();m.BACKUP.parent.mkdir(parents=True)
 seeds={}
 for kind,content in [('original',b'PINNED ORIGINAL'),('candidate',b'PINNED R9 CANDIDATE'),('unexpected',b'UNRELATED USER OBJECT')]:
  p=root/'seeds'/kind;(p/'Contents/MacOS').mkdir(parents=True);(p/'Contents/Resources/empty').mkdir(parents=True)
  binary=p/'Contents/MacOS/Sattari Auto Pitch';binary.write_bytes(content);binary.chmod(0o751)
  (p/'Contents/Resources/data').write_bytes(content+b' resource');(p/'Contents/Resources/link').symlink_to('data');seeds[kind]=p
 original=m.inventory(seeds['original']);candidate=m.inventory(seeds['candidate']);m.ORIGINAL_BINARY_SHA=original['Contents/MacOS/Sattari Auto Pitch']['sha256']
 paths={'installed':m.INSTALLED,'backup':m.BACKUP,'tested':m.TESTED,'stage':m.STAGE}
 for name,kind in states.items():
  path=paths[name];path.parent.mkdir(parents=True,exist_ok=True)
  if kind=='broken-symlink':path.symlink_to(root/'missing-target')
  elif kind=='empty':path.mkdir()
  elif kind!='absent':shutil.copytree(seeds[kind],path,symlinks=True)
 record={'status':status,'candidate_manifest_sha256':m.MANIFEST_SHA,'installed':str(m.INSTALLED),'backup':str(m.BACKUP),'tested':str(m.TESTED),'candidate':str(m.CANDIDATE),'original_inventory':original,'candidate_inventory':candidate}
 m.RECORD.write_text(json.dumps(record))
 return record,original,candidate,paths

def run_case(name,states,success,status='stale journal label',inject=None):
 with tempfile.TemporaryDirectory(prefix='autopitch-r9-recovery-control-') as temp:
  root=Path(temp);record,original,candidate,paths=setup(root,states,status)
  before={k:m.inventory(v) if v.is_dir() and not v.is_symlink() else ('symlink',str(v.readlink())) if v.is_symlink() else None for k,v in paths.items()}
  actual_move=m.move_verified
  def guarded(source,destination,expected):
   assert source.is_relative_to(root) and destination.is_relative_to(root),'Refuse any real installation path'
   if inject:inject(source,destination,expected,paths)
   return actual_move(source,destination,expected)
  m.move_verified=guarded
  error=None
  try:m.restore_transaction(record)
  except (RuntimeError,OSError) as exc:error=str(exc)
  finally:m.move_verified=actual_move
  if success:
   assert error is None,error
   assert m.inventory(m.INSTALLED)==original
   assert (m.INSTALLED/'Contents/Resources/empty').is_dir()
   assert (m.INSTALLED/'Contents/Resources/link').is_symlink()
   assert (m.INSTALLED/'Contents/MacOS/Sattari Auto Pitch').stat().st_mode&0o777==0o751
   # Restore is idempotent, including a final move completed before status saved.
   m.restore_transaction(record);assert m.inventory(m.INSTALLED)==original
  else:
   assert error is not None,'Unexpected state must not be overwritten'
   for k,path in paths.items():
    if inject:continue
    after=m.inventory(path) if path.is_dir() and not path.is_symlink() else ('symlink',str(path.readlink())) if path.is_symlink() else None
    assert after==before[k],(name,k)
  if inject:
   assert m.inventory(m.INSTALLED)==candidate and m.inventory(m.BACKUP)==original
   assert not m.TESTED.exists()
   m.restore_transaction(record);assert m.inventory(m.INSTALLED)==original
  checks.append({'name':name,'passed':True,'expected_rejection':not success,'error':error})

for name,states in [
 ('journal-before-stage',{'installed':'original'}),
 ('stage-verified-before-backup',{'installed':'original','stage':'candidate'}),
 ('interrupted-install-after-backup',{'backup':'original','stage':'candidate'}),
 ('candidate-installed-before-final-journal',{'installed':'candidate','backup':'original'}),
 ('interrupted-restore-after-candidate-move',{'backup':'original','tested':'candidate'}),
 ('restore-completed-before-final-journal',{'installed':'original','tested':'candidate'}),
 ('already-restored-backup-copy-preserved',{'installed':'original','backup':'original','tested':'candidate'})]:run_case(name,states,True)
for role in ['installed','backup','tested','stage']:
 states={'installed':'candidate','backup':'original'};states[role]='unexpected';run_case('preserve-unexpected-'+role,states,False)
run_case('preserve-broken-installed-symlink',{'installed':'broken-symlink','backup':'original'},False)
run_case('preserve-existing-tested-candidate',{'installed':'candidate','backup':'original','tested':'candidate'},False)
run_case('preserve-empty-tested-directory',{'installed':'candidate','backup':'original','tested':'empty'},False)
run_case('missing-original-not-replaced',{'installed':'candidate'},False)

def fail_original_move(source,destination,expected,paths):
 if source==paths['backup']:raise OSError('injected original rename failure')
run_case('failed-original-move-rolls-back-candidate',{'installed':'candidate','backup':'original'},False,inject=fail_original_move)
with tempfile.TemporaryDirectory(prefix='autopitch-r9-recovery-control-') as temp:
 root=Path(temp);record,original,candidate,paths=setup(root,{'installed':'original'})
 stale=m.RECORD.with_suffix('.tmp');stale.write_bytes(b'PRESERVE FOREIGN TEMP');m.restore_transaction(record)
 assert stale.read_bytes()==b'PRESERVE FOREIGN TEMP';checks.append({'name':'preserve-existing-transaction-temp','passed':True})
with tempfile.TemporaryDirectory(prefix='autopitch-r9-recovery-control-') as temp:
 root=Path(temp);record,original,candidate,paths=setup(root,{'installed':'candidate','backup':'original'})
 record['installed']=str(root/'unapproved-destination');before=m.inventory(root)
 try:m.restore_transaction(record);raise AssertionError('Unapproved transaction path accepted')
 except RuntimeError:pass
 assert m.inventory(root)==before;checks.append({'name':'reject-modified-transaction-path','passed':True})
summary={'scope':'Synthetic filesystem transition controls only. Every path is under TemporaryDirectory; no real installed/candidate bundle was read, installed or restored.','script_sha256':hashlib.sha256((HERE/'qualify_install_r9.py').read_bytes()).hexdigest(),'checks':checks,'passed':len(checks),'total':len(checks)}
(HERE/'installer-recovery-controls-r9.json').write_text(json.dumps(summary,indent=2)+'\n');print(json.dumps(summary,indent=2))
