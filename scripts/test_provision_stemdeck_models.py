import hashlib
import io
from pathlib import Path
import tarfile
import tempfile
import unittest

from provision_stemdeck_models import MODELS, provision


class ModelProvisionTests(unittest.TestCase):
    def archive(self, root, names=MODELS, symlink=False):
        archive = root / "models.tar.gz"
        with tarfile.open(archive, "w:gz") as bundle:
            for name in names:
                member = tarfile.TarInfo("weights/" + name)
                if symlink:
                    member.type = tarfile.SYMTYPE
                    member.linkname = "/etc/passwd"
                    bundle.addfile(member)
                else:
                    data = b"synthetic test weight"
                    member.size = len(data)
                    bundle.addfile(member, io.BytesIO(data))
        return archive, hashlib.sha256(archive.read_bytes()).hexdigest()

    def test_verified_complete_archive(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            archive, digest = self.archive(root)
            provision(archive, digest, root / "output")
            self.assertEqual({p.name for p in (root / "output").iterdir()}, set(MODELS))

    def test_mismatch_leaves_existing_files_untouched(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            archive, _ = self.archive(root)
            with self.assertRaisesRegex(ValueError, "mismatch"):
                provision(archive, "0" * 64, root / "output")
            self.assertFalse((root / "output").exists())

    def test_incomplete_duplicate_and_symlink_archives_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for names, symlink in [(MODELS[:2], False), (MODELS + MODELS[:1], False), (MODELS, True)]:
                archive, digest = self.archive(root, names, symlink)
                with self.assertRaises(ValueError):
                    provision(archive, digest, root / "output")
                self.assertFalse((root / "output").exists())


if __name__ == "__main__":
    unittest.main()
