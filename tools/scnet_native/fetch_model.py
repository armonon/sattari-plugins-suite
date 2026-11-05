#!/usr/bin/env python3
"""Fetch the pinned portable Core ML package; verify before extracting."""
import hashlib
from pathlib import Path
import tempfile
import urllib.request
import zipfile

URL = "https://github.com/demixr/scnet-executorch/releases/download/v0.1.2/scnet_coreml.mlpackage.zip"
SHA256 = "d15357c0abc901defb76282178966b0c41cc3e7b9ad34a8a0fd4598b11043c2f"
SIZE = 34_543_230
destination = Path(__file__).resolve().parent / "Models"
target = destination / "scnet_coreml.mlpackage"
if target.exists():
    raise SystemExit(f"Already present (not revalidated or overwritten): {target}")
destination.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(prefix="stemlab-model-") as directory:
    archive = Path(directory) / "model.zip"
    digest = hashlib.sha256()
    total = 0
    with urllib.request.urlopen(URL, timeout=60) as response, archive.open("wb") as output:
        while block := response.read(1024 * 1024):
            total += len(block)
            if total > SIZE:
                raise RuntimeError("Model archive exceeds pinned size")
            digest.update(block)
            output.write(block)
    if total != SIZE or digest.hexdigest() != SHA256:
        raise RuntimeError("Model archive does not match the pinned artifact")
    with zipfile.ZipFile(archive) as package:
        if sum(entry.file_size for entry in package.infolist()) > 200_000_000:
            raise RuntimeError("Model archive exceeds extraction limit")
        for entry in package.infolist():
            path = Path(entry.filename)
            if path.is_absolute() or ".." in path.parts or (entry.external_attr >> 16) & 0o170000 == 0o120000:
                raise RuntimeError("Unsafe model archive entry")
        package.extractall(destination)
if not target.is_dir():
    raise RuntimeError("Archive is missing the expected Core ML package")
print(f"Verified model: {target}")
