#!/usr/bin/env python3
"""Validate local packet files, shuffle and HTTP; does not claim audible playback."""
from pathlib import Path
import argparse, hashlib, json, re, subprocess, sys, time, urllib.request

parser=argparse.ArgumentParser();parser.add_argument('--packet',type=Path,required=True)
parser.add_argument('--out',type=Path,required=True);args=parser.parse_args()
root=args.packet.resolve();html=(root/'index.html').read_bytes()
data=json.loads(re.search(rb'<script id="packet-data" type="application/json">([\s\S]*?)</script>',html)[1])
manifest=json.loads((root/'packet-manifest.json').read_text());checks=0
assert manifest['packet_id']==data['packet_id'];checks+=1
for item in manifest['files']:
    p=(root/item['path']).resolve();assert p.is_relative_to(root)
    assert p.stat().st_size==item['bytes']
    assert hashlib.sha256(p.read_bytes()).hexdigest()==item['sha256'];checks+=1
assert len(data['trials'])==15 and len({t['id'] for t in data['trials']})==15;checks+=1
labels=[c['label'] for c in manifest['candidate_identities']]
for trial in data['trials']:
    swap=int(hashlib.sha256((data['seed']+'\0'+trial['id']).encode()).hexdigest(),16)%2
    expected=labels[::-1] if swap else labels
    assert [trial['versions'][letter]['label'] for letter in 'AB']==expected;checks+=1
    for letter in 'AB':
        for kind in ['raw','aligned']:
            assert (root/trial['versions'][letter][kind]).is_file()
    assert (root/trial['dry']).is_file()
assert 'CC-BY-4.0' in (root/'ATTRIBUTION.txt').read_text();checks+=1
asset_urls={}
for name,pattern in [('packet.js',rb'<script src="([^"]+)"'),('packet.css',rb'<link rel="stylesheet" href="([^"]+)"')]:
    match=re.search(pattern,html);assert match,'missing interface asset'
    url=match[1].decode();digest=hashlib.sha256((root/name).read_bytes()).hexdigest()
    assert url==name+'?v='+digest,'interface asset URL must contain its exact content hash'
    assert data['asset_urls'][name]==url and data['interface_sha256'][name]==digest
    asset_urls[name]=url;checks+=1
assert not args.out.exists()
server=None;server_checks=[]
try:
    for attempt in range(2):
        server=subprocess.Popen([sys.executable,str(root/'serve.py')],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        for retry in range(40):
            if server.poll() is not None:
                raise RuntimeError(server.communicate()[1].decode())
            try:
                with urllib.request.urlopen('http://127.0.0.1:8766/',timeout=1) as response:
                    content=response.read()
                    assert 'no-store' in response.headers.get('Cache-Control','') and 'no-cache' in response.headers.get('Cache-Control','')
                assert content==html,'Port8766 served different content; existing server was not terminated'
                break
            except (OSError,ConnectionError): time.sleep(.05)
        else: raise RuntimeError('local server startup timed out')
        server_checks.append('exact index bytes on stable origin, start '+str(attempt+1))
        for name,url in {'index.html':'',**asset_urls}.items():
            request=urllib.request.Request('http://127.0.0.1:8766/'+url,
                headers={'If-Modified-Since':'Wed, 31 Dec 9999 23:59:59 GMT','If-None-Match':'"stale-packet-asset"'})
            with urllib.request.urlopen(request,timeout=2) as response:
                assert response.status==200,'interface conditional request must not reuse stale bytes'
                assert response.read()==(root/name).read_bytes()
                policy=response.headers.get('Cache-Control','')
                assert 'no-store' in policy and 'no-cache' in policy
            server_checks.append('fresh exact '+name+' under stale conditional headers, start '+str(attempt+1))
        if attempt==0:
            duplicate=subprocess.run([sys.executable,str(root/'serve.py')],capture_output=True,timeout=5)
            assert duplicate.returncode!=0 and b'Could not bind127.0.0.1:8766' in duplicate.stderr
            server_checks.append('busy port fails clearly')
        server.terminate();server.wait(timeout=5);server=None
finally:
    if server is not None:
        server.terminate();server.wait(timeout=5)
result={'passed':True,'file_and_shuffle_checks':checks,'server_checks':server_checks,
        'packet_id':data['packet_id'],'versioned_asset_urls':asset_urls,'browser_playback_verified':False,
        'scope':'File integrity, deterministic A/B order and local HTTP only; no audible or perceptual verdict.'}
args.out.write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result,indent=2))
