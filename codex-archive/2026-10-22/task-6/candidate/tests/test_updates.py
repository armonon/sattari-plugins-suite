import sys,json,base64,unittest,hashlib
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'src'))
from update_manifest import inspect
class Updates(unittest.TestCase):
 def setUp(self):
  self.p=dict(schemaVersion=1,product='g-funk',version='0.2.0',platform='macos',architecture='arm64',minimumOS='12.0.0',hostInfo='Host validation pending',assetURL='https://example.invalid/releases/g.zip',releaseNotesURL='https://example.invalid/releases/notes',sizeBytes=100,sha256=hashlib.sha256(b'x').hexdigest())
 def raw(self):return json.dumps(dict(payload=base64.b64encode(json.dumps(self.p).encode()).decode(),signature=base64.b64encode(b'FIXTURE ONLY').decode(),keyId='fixture')).encode()
 def check(self,raw=None,**kw):
  a=dict(current='0.1.0',platform='macos',architecture='arm64',os_version='15.0.0',origin='https://example.invalid',verify_signature=lambda k,p,s:k=='fixture'and s==b'FIXTURE ONLY');a.update(kw);return inspect(self.raw()if raw is None else raw,**a)
 def test_newer(self):self.assertTrue(self.check()['updateAvailable'])
 def test_equal_older(self):
  for v in ['0.1.0','0.0.9']:self.p['version']=v;self.assertFalse(self.check()['updateAvailable'])
 def test_fail_closed(self):
  for kw in [dict(verify_signature=None),dict(verify_signature=lambda *a:False),dict(platform='windows'),dict(architecture='x86_64'),dict(os_version='10.0.0')]:
   with self.assertRaises(ValueError):self.check(**kw)
 def test_bad_payloads(self):
  for k,v in [('assetURL','http://example.invalid/a'),('assetURL','https://other.invalid/a'),('assetURL','https://user@example.invalid/a'),('sizeBytes',True),('sizeBytes',0),('sha256','bad'),('version','0.2.0-beta'),('schemaVersion',True)]:
   old=self.p[k];self.p[k]=v
   with self.assertRaises(ValueError):self.check()
   self.p[k]=old
 def test_duplicate_size(self):
  for raw in [b'{"payload":"","payload":""}',b'x'*16385,b'{}']:
   with self.assertRaises(ValueError):self.check(raw)
if __name__=='__main__':unittest.main()
