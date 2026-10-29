#!/usr/bin/env python3
"""Install only the three approved weights from a checksum-pinned CI archive.

Download/provenance approval is owned by release infrastructure. Never extract
arbitrary archive paths, symlinks, or unverified files into the checkout.
"""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import tarfile
import tempfile

MODELS = ("neural-model.onnx", "beat-model.onnx", "keynet.onnx")


def provision(archive, expected, destination):
    if len(expected) != 64 or any(c not in "0123456789abcdef" for c in expected.lower()):
        raise ValueError("A SHA-256 digest from approved release infrastructure is required")
    with open(archive, "rb") as stream:
        checksum = hashlib.sha256()
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            checksum.update(chunk)
        digest = checksum.hexdigest()
    if digest != expected.lower():
        raise ValueError("Model archive SHA-256 mismatch; nothing installed")
    with tarfile.open(archive, "r:gz") as bundle:
        selected = {}
        for member in bundle.getmembers():
            name = Path(member.name).name
            if name not in MODELS:
                continue
            if name in selected or not member.isfile() or member.size <= 0:
                raise ValueError("Duplicate, empty, or non-regular model member")
            if member.size > 2 * 1024**3:
                raise ValueError("Model exceeds 2 GiB release limit")
            selected[name] = member
        if set(selected) != set(MODELS):
            raise ValueError("Archive must contain all three approved model files")
        destination.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".weights-", dir=destination) as temporary:
            for name, member in selected.items():
                with bundle.extractfile(member) as source, open(Path(temporary) / name, "wb") as target:
                    shutil.copyfileobj(source, target)
            for name in MODELS:
                os.replace(Path(temporary) / name, destination / name)
    print("Provisioned three checksum-verified model files (licensing approval is separate).")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("sha256")
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    provision(args.archive, args.sha256, args.destination)
