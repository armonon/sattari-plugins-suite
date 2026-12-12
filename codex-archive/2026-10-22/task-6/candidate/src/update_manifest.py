"""Offline update-policy prototype. No networking, key generation or installation.
Production must supply a real detached-signature verifier backed by an approved
embedded release public key. A checksum alone never authenticates a release.
"""
import base64, json, re
from urllib.parse import urlsplit

def _pairs(pairs):
    out = {}
    for key, value in pairs:
        if key in out: raise ValueError('duplicate key')
        out[key] = value
    return out

def version(value):
    if not isinstance(value, str) or not re.fullmatch(r'\d+\.\d+\.\d+', value):
        raise ValueError('unsupported version; prereleases require explicit policy')
    parts = tuple(map(int, value.split('.')))
    if any(x > 65535 for x in parts): raise ValueError('version overflow')
    return parts

def inspect(raw, *, current, platform, architecture, os_version, origin,
            verify_signature=None):
    if not isinstance(raw, bytes) or len(raw) > 16384: raise ValueError('manifest size/type')
    envelope = json.loads(raw, object_pairs_hook=_pairs,
                         parse_constant=lambda _: (_ for _ in ()).throw(ValueError('nonfinite JSON')))
    if set(envelope) != {'payload', 'signature', 'keyId'}: raise ValueError('envelope schema')
    if not isinstance(envelope['payload'], str): raise ValueError('payload type')
    try:
        payload = base64.b64decode(envelope['payload'], validate=True)
        signature = base64.b64decode(envelope['signature'], validate=True)
    except Exception as e: raise ValueError('base64') from e
    if len(payload) > 8192 or not signature or len(signature) > 1024: raise ValueError('signed payload size')
    key_id = envelope['keyId']
    if not isinstance(key_id, str) or not re.fullmatch(r'[a-zA-Z0-9_-]{1,64}',key_id): raise ValueError('key ID')
    if verify_signature is None or verify_signature(key_id, payload, signature) is not True:
        raise ValueError('untrusted signature')
    p = json.loads(payload, object_pairs_hook=_pairs)
    required = {'schemaVersion','product','version','platform','architecture','minimumOS','hostInfo','assetURL','releaseNotesURL','sizeBytes','sha256'}
    if set(p) != required or type(p['schemaVersion']) is not int or p['schemaVersion'] != 1 or p['product'] != 'g-funk': raise ValueError('payload schema')
    if p['platform'] != platform or p['architecture'] != architecture: raise ValueError('incompatible target')
    if version(p['minimumOS']) > version(os_version): raise ValueError('OS too old')
    if type(p['sizeBytes']) is not int or not 1 <= p['sizeBytes'] <= 512*1024*1024: raise ValueError('asset size')
    if not isinstance(p['sha256'],str) or not re.fullmatch('[0-9a-f]{64}',p['sha256']): raise ValueError('checksum')
    if not isinstance(p['hostInfo'],str) or not 1 <= len(p['hostInfo']) <= 512: raise ValueError('host information')
    expected = urlsplit(origin)
    if expected.scheme != 'https' or not expected.hostname or expected.username or expected.password: raise ValueError('origin')
    for field in ['assetURL','releaseNotesURL']:
        if not isinstance(p[field],str) or len(p[field]) > 2048: raise ValueError('URL type/length')
        u = urlsplit(p[field])
        if u.scheme != 'https' or u.netloc != expected.netloc or u.username or u.password or u.fragment: raise ValueError('unapproved URL')
    return {'updateAvailable':version(p['version']) > version(current), 'release':p,
            'action':'manual download only; installation is never executed'}
