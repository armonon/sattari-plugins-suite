#!/usr/bin/env python3
"""Exercise an actual old-to-new packet server restart on one origin; no audio rendering."""
from pathlib import Path
import hashlib
import json
import re
import subprocess
import sys
import time
import urllib.error
import urllib.request

Q = Path(__file__).resolve().parent
OUT = Q / 'listening-cache-fix/final-upgrade'
ORIGIN = 'http://127.0.0.1:8769/'
STALE = {'If-Modified-Since': 'Wed, 31 Dec 9999 23:59:59 GMT'}


def fetch(path='', headers=None):
    request = urllib.request.Request(ORIGIN + path, headers=headers or {})
    try:
        response = urllib.request.urlopen(request, timeout=2)
    except urllib.error.HTTPError as error:
        response = error
    with response:
        return response.status, dict(response.headers), response.read()


def serve(folder, label, callback):
    with (OUT / (label + '-server.log')).open('x') as log:
        process = subprocess.Popen([sys.executable, str(folder / 'serve.py'), '--port', '8769'],
                                   stdout=log, stderr=subprocess.STDOUT)
        try:
            expected = (folder / 'index.html').read_bytes()
            for _ in range(40):
                assert process.poll() is None, 'test server could not bind; existing server is left intact'
                try:
                    status, _, body = fetch()
                    assert status == 200 and body == expected, 'unexpected server on test origin'
                    break
                except OSError:
                    time.sleep(.05)
            else:
                raise AssertionError('test server did not start')
            return callback()
        finally:
            if process.poll() is None:
                process.terminate()
            process.wait(timeout=5)


def main():
    OUT.mkdir(exist_ok=False)
    previous = Q / 'r7-listening-packet-preview'
    current = Q / 'r9-listening-packet-preview-v3'
    old_html = (previous / 'index.html').read_bytes()
    new_html = (current / 'index.html').read_bytes()
    old_url = re.search(rb'<script src="([^"]+)"', old_html)[1].decode()
    new_data = json.loads(re.search(rb'<script id="packet-data" type="application/json">([\s\S]*?)</script>', new_html)[1])
    new_url = new_data['asset_urls']['packet.js']
    assert old_url == 'packet.js' and new_url != old_url
    assert (previous / 'packet.js').read_bytes() != (current / 'packet.js').read_bytes()
    records = []

    def baseline():
        status, _, body = fetch(old_url)
        assert status == 200 and body == (previous / 'packet.js').read_bytes()
        conditional, _, _ = fetch(old_url, STALE)
        assert conditional == 304, 'positive control must reproduce old timestamp-based cache reuse'
        return {'phase': 'old_server', 'asset_url': old_url, 'conditional_status': conditional,
                'cached_script_sha256': hashlib.sha256(body).hexdigest()}

    records.append(serve(previous, 'old', baseline))

    def upgraded():
        checks = []
        for filename, url in [('index.html', ''), *new_data['asset_urls'].items(), ('packet.js', 'packet.js')]:
            status, headers, body = fetch(url, {**STALE, 'If-None-Match': '"previous-interface"'})
            assert status == 200 and body == (current / filename).read_bytes()
            assert 'no-store' in headers['Cache-Control'] and 'no-cache' in headers['Cache-Control']
            checks.append({'file': filename, 'url': url, 'status': status,
                           'sha256': hashlib.sha256(body).hexdigest(), 'cache_control': headers['Cache-Control']})
        return {'phase': 'upgraded_server', 'checks': checks}

    records.append(serve(current, 'new', upgraded))
    records.append(serve(current, 'new-restart', upgraded))
    result = {'passed': True, 'origin': ORIGIN, 'old_url': old_url, 'new_url': new_url,
              'old_cached_url_cannot_alias_new_content_url': True, 'records': records,
              'all_test_servers_exited': True,
              'scope': 'Actual HTTP server old-to-new restart, versioned asset identity and conditional cache controls. No browser or audible verdict inferred.'}
    with (OUT / 'same-origin-restart-results.json').open('x') as stream:
        stream.write(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
