#!/usr/bin/env python3
"""Temporarily install the four tuning bundles, with durable, verified recovery.

Only ~/Library/Audio/Plug-Ins/{Components,VST3} is addressed. This tool never
terminates hosts, clears caches, changes preferences, touches system bundles or
deletes its external backups. Use a persistent --transaction directory outside
the checkout. Close hosts before prepare/install/restore. On interruption, close
hosts and run restore with the same transaction; there is deliberately no force.
Private backup manifests (including xattrs) are not release-package evidence.
"""
from __future__ import annotations

import argparse
import base64
import ctypes
import errno
import fcntl
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import stat
import subprocess
import sys
from datetime import datetime, timezone
import uuid

ROOT = Path(__file__).resolve().parents[1]
BUNDLES = (("AU", "Components", "Sattari Auto Pitch.component"),
           ("AU", "Components", "POLY.component"),
           ("VST3", "VST3", "Sattari Auto Pitch.vst3"),
           ("VST3", "VST3", "POLY.vst3"))
HOST_NAMES = {"logic pro", "logic pro creator studio", "live", "fl studio", "osxfl",
              "garageband", "reaper", "studio one", "cubase", "nuendo",
              "bitwig studio", "pro tools", "pluginval", "auvaltool"}


def utc():
    return datetime.now(timezone.utc).isoformat()


def sha(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for data in iter(lambda: f.read(1024 * 1024), b""):
            h.update(data)
    return h.hexdigest()


def native():
    if sys.platform != "darwin":
        raise ValueError("This installation transaction is macOS-only")
    return ctypes.CDLL("/usr/lib/libSystem.B.dylib", use_errno=True)


def xattrs(path):
    """Read raw file/directory/symlink attributes without following symlinks."""
    libc = native()
    listing = libc.listxattr
    listing.argtypes = (ctypes.c_char_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int)
    listing.restype = ctypes.c_ssize_t
    getting = libc.getxattr
    getting.argtypes = (ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p,
                       ctypes.c_size_t, ctypes.c_uint32, ctypes.c_int)
    getting.restype = ctypes.c_ssize_t
    encoded = os.fsencode(path)
    size = listing(encoded, None, 0, 1)  # XATTR_NOFOLLOW
    if size < 0:
        raise OSError(ctypes.get_errno(), "Cannot inventory extended attributes", str(path))
    buf = ctypes.create_string_buffer(size or 1)
    size = listing(encoded, buf, size, 1)
    if size < 0:
        raise OSError(ctypes.get_errno(), "Extended attributes changed during inventory", str(path))
    result = {}
    for name in buf.raw[:size].split(b"\0"):
        if not name:
            continue
        length = getting(encoded, name, None, 0, 0, 1)
        if length < 0:
            raise OSError(ctypes.get_errno(), "Cannot read extended attribute", str(path))
        value = ctypes.create_string_buffer(length or 1)
        read = getting(encoded, name, value, length, 0, 1)
        if read != length:
            raise ValueError(f"Extended attribute changed during inventory: {path}")
        result[os.fsdecode(name)] = base64.b64encode(value.raw[:length]).decode("ascii")
    return result


def acl_text(path):
    """ACL-only user changes must also prevent restoration over their files."""
    libc = native()
    get_acl = libc.acl_get_link_np
    get_acl.argtypes = (ctypes.c_char_p, ctypes.c_int)
    get_acl.restype = ctypes.c_void_p
    to_text = libc.acl_to_text
    to_text.argtypes = (ctypes.c_void_p, ctypes.POINTER(ctypes.c_ssize_t))
    to_text.restype = ctypes.c_void_p
    free_acl = libc.acl_free
    free_acl.argtypes = (ctypes.c_void_p,)
    free_acl.restype = ctypes.c_int
    acl = get_acl(os.fsencode(path), 0x100)  # ACL_TYPE_EXTENDED, no link traversal
    if not acl:
        error = ctypes.get_errno()
        # Darwin returns ENOENT for an existing object with no extended ACL,
        # including symlinks. Prove the object itself still exists with lstat.
        if error == errno.ENOENT:
            path.lstat()
            return None
        raise OSError(error, "Cannot inventory ACL", str(path))
    text = None
    try:
        size = ctypes.c_ssize_t()
        text = to_text(acl, ctypes.byref(size))
        if not text:
            raise OSError(ctypes.get_errno(), "Cannot serialize ACL", str(path))
        return ctypes.string_at(text, size.value).decode("utf-8")
    finally:
        if text:
            free_acl(text)
        free_acl(acl)


def inventory(root):
    """Record directories too; do not traverse links or accept special files."""
    if not os.path.lexists(root):
        return None
    result = {}

    def visit(path, relative):
        st = path.lstat()
        entry = {"mode": stat.S_IMODE(st.st_mode), "xattrs": xattrs(path), "acl": acl_text(path)}
        if stat.S_ISLNK(st.st_mode):
            entry.update(type="symlink", target=os.readlink(path))
        elif stat.S_ISREG(st.st_mode):
            entry.update(type="file", size=st.st_size, sha256=sha(path))
        elif stat.S_ISDIR(st.st_mode):
            entry["type"] = "directory"
        else:
            raise ValueError(f"Unsupported special file: {path}")
        result[relative] = entry
        if entry["type"] == "directory":
            for child in sorted(path.iterdir()):
                visit(child, child.name if relative == "." else relative + "/" + child.name)

    visit(root, ".")
    return result


def sync_directory(path):
    fd = os.open(path, os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def atomic_json(path, data):
    temp = path.with_name(path.name + "." + uuid.uuid4().hex + ".tmp")
    with temp.open("x") as f:
        json.dump(data, f, indent=2, sort_keys=True)
        f.write("\n")
        f.flush()
        os.fsync(f.fileno())
    os.replace(temp, path)
    sync_directory(path.parent)


def rename_exclusive(source, destination):
    rename = native().renamex_np
    rename.argtypes = (ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint)
    rename.restype = ctypes.c_int
    if rename(os.fsencode(source), os.fsencode(destination), 4):  # RENAME_EXCL
        raise OSError(ctypes.get_errno(), "Exclusive rename refused", str(destination))
    sync_directory(destination.parent)
    if source.parent != destination.parent:
        sync_directory(source.parent)


def copy_verified(source, destination, expected):
    if os.path.lexists(destination):
        raise ValueError(f"Copy destination already exists: {destination}")
    destination.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["/usr/bin/ditto", "--rsrc", "--extattr", "--acl",
                    str(source), str(destination)], check=True)
    if inventory(source) != expected or inventory(destination) != expected:
        raise ValueError(f"Copy changed bytes, modes, symlinks, xattrs or ACLs: {destination}")
    # The manifest must not claim a durable backup while its contents remain
    # only in the copy process's dirty filesystem cache.
    for relative, entry in expected.items():
        if entry["type"] == "file":
            fd = os.open(destination / relative, os.O_RDONLY)
            try:
                os.fsync(fd)
            finally:
                os.close(fd)
    for relative, entry in reversed(list(expected.items())):
        if entry["type"] == "directory":
            sync_directory(destination / relative)
    sync_directory(destination.parent)


def hosts_closed():
    output = subprocess.check_output(["/bin/ps", "-axo", "pid=,comm="], text=True)
    active = []
    for line in output.splitlines():
        parts = line.strip().split(None, 1)
        if len(parts) != 2:
            continue
        pid, executable = parts
        name = Path(executable).name.lower()
        if (name in HOST_NAMES or "auhostingservice" in name
                or any(name.startswith(prefix) for prefix in ("cubase ", "nuendo ", "studio one "))):
            active.append({"pid": int(pid), "executable": executable})
    if active:
        raise ValueError("Close audio hosts/validators before replacement; nothing was terminated: "
                         + json.dumps(active))


def no_symlink_ancestors(path):
    for item in (path, *path.parents):
        if item.is_symlink():
            raise ValueError(f"Refusing symlinked installation/transaction path: {item}")


class Transaction:
    def __init__(self, directory, home=None, repository=None, host_check=hosts_closed):
        self.home = (home or Path.home()).resolve()
        self.repository = (repository or ROOT).resolve()
        self.directory = Path(directory).absolute()
        no_symlink_ancestors(self.directory)
        self.directory = self.directory.resolve()
        self.plugins = self.home / "Library/Audio/Plug-Ins"
        for forbidden in (self.repository, self.plugins, Path("/Library/Audio/Plug-Ins")):
            if self.directory == forbidden or forbidden in self.directory.parents:
                raise ValueError("Use an external transaction directory outside the checkout and plugin folders")
        if self.directory == self.home or self.directory in self.plugins.parents:
            raise ValueError("Transaction must not contain the user plugin installation")
        self.host_check = host_check
        self.manifest = self.directory / "transaction.json"
        self.marker = self.plugins / ".sattari-tuning-active.json"
        self.lock = None

    def __enter__(self):
        no_symlink_ancestors(self.plugins)
        self.plugins.mkdir(parents=True, exist_ok=True)
        lock = self.plugins / ".sattari-tuning-transaction.lock"
        no_symlink_ancestors(lock)
        self.lock = lock.open("a+")
        try:
            fcntl.flock(self.lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            self.lock.close()
            raise ValueError("Another tuning installation transaction is running")
        return self

    def __exit__(self, *_):
        fcntl.flock(self.lock, fcntl.LOCK_UN)
        self.lock.close()

    def target(self, item):
        match = next((b for b in BUNDLES if b[0] + "/" + b[2] == item["bundle"]), None)
        if match is None:
            raise ValueError("Manifest contains an unexpected bundle")
        path = self.plugins / match[1] / match[2]
        no_symlink_ancestors(path)
        return path

    def backup(self, item):
        path = self.directory / "originals" / item["bundle"]
        no_symlink_ancestors(path)
        return path

    def scratch(self, item):
        path = self.target(item).parent / (".sattari-tuning-" + self.data["id"] + "-" + self.target(item).stem)
        no_symlink_ancestors(path)
        return path

    def save(self, operation):
        self.data["events"].append({"utc": utc(), "operation": operation})
        atomic_json(self.manifest, self.data)

    def active(self, allow_self=False):
        no_symlink_ancestors(self.marker)
        if self.marker.exists():
            marker = json.loads(self.marker.read_text())
            if not allow_self or marker != {"id": self.data["id"], "transaction": str(self.directory)}:
                raise ValueError("An existing transaction must be restored first: " + str(marker.get("transaction")))

    def load(self):
        no_symlink_ancestors(self.manifest)
        self.data = json.loads(self.manifest.read_text())
        if (self.data.get("schemaVersion") != 1 or self.data.get("home") != str(self.home)
                or len(self.data.get("items", [])) != 4
                or {i["bundle"] for i in self.data["items"]} != {f + "/" + n for f, _, n in BUNDLES}
                or not isinstance(self.data.get("id"), str)
                or len(self.data["id"]) != 32
                or any(c not in "0123456789abcdef" for c in self.data["id"])):
            raise ValueError("Invalid or different-user transaction manifest")
        for item in self.data["items"]:
            self.target(item)
            if inventory(self.backup(item)) != item["original"]:
                raise ValueError("Backup failed exact verification: " + item["bundle"])

    def prepare(self, candidate, expected_id):
        self.host_check()
        self.active()
        if self.directory.exists():
            raise ValueError("Never overwrite a transaction directory")
        candidate = Path(candidate).resolve(strict=True)
        items = []
        for fmt, _, name in BUNDLES:
            source = candidate / fmt / name
            if source.is_symlink() or not source.is_dir():
                raise ValueError(f"Candidate bundle missing or symlinked: {source}")
            info = plistlib.loads((source / "Contents/Info.plist").read_bytes())
            if not expected_id or info.get("SattariCandidateID") != expected_id:
                raise ValueError(f"Wrong or missing compiled candidate identity: {source}")
            captured = inventory(source)
            for name_, entry in captured.items():
                if entry["type"] == "symlink":
                    (source / name_).resolve(strict=True).relative_to(source)
            item = {"bundle": fmt + "/" + name, "original": None,
                    "candidate": captured, "status": "prepared"}
            target = self.target(item)
            item["original"] = inventory(target)
            items.append(item)
        self.directory.mkdir(parents=True, mode=0o700)
        self.data = {"schemaVersion": 1, "id": uuid.uuid4().hex, "home": str(self.home),
                     "candidateRoot": str(candidate), "candidateId": expected_id,
                     "status": "preparing", "createdUtc": utc(), "items": items, "events": []}
        self.save("prepare-started")
        for item in items:
            if item["original"] is not None:
                copy_verified(self.target(item), self.backup(item), item["original"])
            if inventory(self.target(item)) != item["original"]:
                raise ValueError("Installed bundle changed while backing up")
        self.data["status"] = "prepared"
        self.save("prepare-complete")

    def check_current(self, restoring=False):
        for item in self.data["items"]:
            current = inventory(self.target(item))
            allowed = [item["original"]]
            if self.data["status"] in ("installing", "installed", "restoring"):
                allowed.append(item["candidate"])
                if self.data["status"] in ("installing", "restoring"):
                    allowed.append(None)  # interrupted between exclusive renames
            if current not in allowed:
                raise ValueError("Installed bundle was changed outside this transaction; refusing replacement: " + item["bundle"])
            if not restoring and inventory(Path(self.data["candidateRoot"]) / item["bundle"]) != item["candidate"]:
                raise ValueError("Candidate changed since preparation: " + item["bundle"])

    def install(self):
        self.host_check()
        self.load()
        if self.data["status"] not in ("prepared", "installing", "installed"):
            raise ValueError("Only a prepared or interrupted installation can be installed")
        self.active(allow_self=True)
        self.check_current()
        atomic_json(self.marker, {"id": self.data["id"], "transaction": str(self.directory)})
        self.data["status"] = "installing"
        self.save("install-started")
        for item in self.data["items"]:
            target, scratch = self.target(item), self.scratch(item)
            target.parent.mkdir(parents=True, exist_ok=True)
            scratch.mkdir(exist_ok=True)
            if inventory(target) != item["candidate"]:
                incoming = scratch / "incoming"
                if not incoming.exists():
                    copy_verified(Path(self.data["candidateRoot"]) / item["bundle"], incoming, item["candidate"])
                if inventory(incoming) != item["candidate"]:
                    raise ValueError("Incomplete or changed incoming bundle; restore this transaction")
                self.host_check()
                current = inventory(target)
                if current is not None:
                    if current != item["original"]:
                        raise ValueError("Installed bundle changed before replacement")
                    rename_exclusive(target, scratch / "original")
                rename_exclusive(incoming, target)
                if inventory(target) != item["candidate"]:
                    raise ValueError("Installed candidate differs from prepared inventory")
            item["status"] = "installed"
            self.save("installed " + item["bundle"])
        self.data["status"] = "installed"
        self.save("install-complete")

    def restore(self):
        self.host_check()
        self.load()
        self.active(allow_self=True)
        if self.data["status"] == "preparing":
            raise ValueError("Backup preparation was incomplete; installations were not changed")
        self.check_current(restoring=True)
        self.data["status"] = "restoring"
        self.save("restore-started")
        for item in self.data["items"]:
            target, scratch = self.target(item), self.scratch(item)
            if inventory(target) != item["original"]:
                scratch.mkdir(exist_ok=True)
                incoming = scratch / "restore"
                if item["original"] is not None:
                    if not incoming.exists():
                        copy_verified(self.backup(item), incoming, item["original"])
                    if inventory(incoming) != item["original"]:
                        raise ValueError("Incomplete or changed restore copy; backups remain intact")
                self.host_check()
                current = inventory(target)
                if current is not None:
                    if current != item["candidate"]:
                        raise ValueError("Installed bundle changed before restoration")
                    rename_exclusive(target, scratch / "retired")
                if item["original"] is not None:
                    rename_exclusive(incoming, target)
            if inventory(target) != item["original"]:
                raise ValueError("Restored bundle does not match original")
            item["status"] = "restored"
            self.save("restored " + item["bundle"])
        self.data["status"] = "restored"
        self.save("restore-complete")
        if self.marker.exists():
            self.active(allow_self=True)
            self.marker.unlink()
            sync_directory(self.marker.parent)
        # Remove only exact, recognizable temporary copies. Preserve any changed
        # scratch content for inspection rather than deleting unexpected data.
        leftovers = []
        for item in self.data["items"]:
            scratch = self.scratch(item)
            if not scratch.exists():
                continue
            for child in scratch.iterdir():
                expected = item["original"] if child.name in ("original", "restore") else item["candidate"]
                if child.name in ("original", "restore", "incoming", "retired") and inventory(child) == expected:
                    shutil.rmtree(child)
                else:
                    leftovers.append(str(child))
            if not any(scratch.iterdir()):
                scratch.rmdir()
        self.data["preservedScratch"] = leftovers
        self.save("cleanup-complete; external backups retained")

    def status(self):
        self.load()
        return {"transaction": str(self.directory), "candidateId": self.data["candidateId"],
                "status": self.data["status"], "backupVerified": True,
                "items": [{"bundle": i["bundle"], "matchesOriginal": inventory(self.target(i)) == i["original"],
                           "matchesCandidate": inventory(self.target(i)) == i["candidate"]} for i in self.data["items"]]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("prepare", "install", "restore", "status"))
    parser.add_argument("--transaction", required=True, type=Path)
    parser.add_argument("--candidate", type=Path, help="Staged directory containing AU/ and VST3/")
    parser.add_argument("--candidate-id")
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("macOS is required")
    if args.operation == "prepare" and (not args.candidate or not args.candidate_id):
        parser.error("prepare requires --candidate and --candidate-id")
    try:
        with Transaction(args.transaction) as transaction:
            if args.operation == "prepare":
                transaction.prepare(args.candidate, args.candidate_id)
            elif args.operation != "status":
                getattr(transaction, args.operation)()
            print(json.dumps(transaction.status(), indent=2))
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        print(str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
