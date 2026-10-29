#!/usr/bin/env python3
"""Install the pinned official ONNX Runtime XCFramework into an ignored local folder."""
from pathlib import Path
import hashlib, urllib.request, zipfile, stat, os
root = Path(__file__).resolve().parents[1] / 'third_party/onnxruntime-ios-1.24.2'
root.mkdir(parents=True, exist_ok=True)
archive = root / 'runtime.zip'
url = 'https://download.onnxruntime.ai/pod-archive-onnxruntime-c-1.24.2.zip'
checksum = 'f7100a992d2a8135168c8afd831e6a58b465349101982aa58b3e11d36e600b54'
if not archive.exists():
    with urllib.request.urlopen(url, timeout=60) as response, archive.open('wb') as output:
        while chunk := response.read(1024 * 1024): output.write(chunk)
if hashlib.sha256(archive.read_bytes()).hexdigest() != checksum:
    raise SystemExit('Runtime checksum mismatch; archive was not extracted.')
with zipfile.ZipFile(archive) as package:
    for name in package.namelist():
        if Path(name).is_absolute() or '..' in Path(name).parts:
            raise SystemExit('Unsafe archive path; archive was not extracted.')
    # A second installation must not extract a symlink's text through the old
    # link into its target (or try to open its target directory as a file).
    for member in package.infolist():
        destination = root / member.filename
        if stat.S_ISLNK(member.external_attr >> 16) and destination.is_symlink():
            destination.unlink()
    package.extractall(root)
    # XCFramework macOS slices use versioned framework symlinks. zipfile alone
    # writes those as text files, which makes the host preview fail to link.
    for member in package.infolist():
        if stat.S_ISLNK(member.external_attr >> 16):
            destination = root / member.filename
            target = package.read(member).decode('utf-8')
            if not (destination.parent / target).resolve().is_relative_to(root.resolve()):
                raise SystemExit('Unsafe framework symlink')
            destination.unlink(missing_ok=True)
            destination.symlink_to(target)
print('Verified ONNX Runtime 1.24.2:', root)
