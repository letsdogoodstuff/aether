"""Disk-only installation tests. No Godot, git history or GPU required."""
from contextlib import redirect_stdout
from hashlib import sha256
from io import StringIO
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from unittest import TestCase, main
from unittest.mock import patch
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import install as kit


class BundleTest(TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.project = Path(tmp.name) / "a game"
        self.project.mkdir()
        (self.project / "project.godot").write_bytes(b"config_version=5\n")
        self.dest = self.project / kit.PREFIX
        self.archive = Path(tmp.name) / "a kit.zip"
        self.data = {kit.PREFIX + name: name.encode() for name in kit.REQUIRED}
        self.data["VERSION.txt"] = self.data[kit.PREFIX + "AETHER_VERSION.txt"]
        self.data[kit.PREFIX + "shaders/.gdignore"] = b""

    def pack(self, corrupt=None):
        with ZipFile(self.archive, "w") as bundle:
            manifest = ""
            for name, data in self.data.items():
                manifest += f"{sha256(data).hexdigest()}  {name}\n"
                bundle.writestr(name, b"bad copy" if name == corrupt else data)
            bundle.writestr("SHA256SUMS", manifest)

    def test_replace_preserves_resource_ids_and_preserves_backup(self):
        self.pack()
        files = kit.read_kit(self.archive)
        self.assertTrue(kit.compare(self.dest, files))
        self.assertFalse(self.dest.exists())
        kit.install(self.project, files)
        self.assertFalse(kit.compare(self.dest, files))
        uid = self.dest / "aether_view.gd.uid"
        uid.write_text("uid://local")
        extra = self.dest / "shaders/unrelated.shader"
        extra.write_bytes(b"previous")
        (self.dest / "bin/aether_godot.dylib").write_bytes(b"mixed")
        self.assertCountEqual(kit.compare(self.dest, files),
                              ["obsolete shaders/unrelated.shader", "bin/aether_godot.dylib"])
        with redirect_stdout(StringIO()):
            kit.install(self.project, files)
            kit.install(self.project, files)  # No second backup of an identical add-on.
        self.assertEqual(uid.read_text(), "uid://local")
        self.assertFalse(kit.compare(self.dest, files))
        self.assertFalse(extra.exists())
        previous, = (self.project / ".godot").glob("aether-backup-*/aether")
        self.assertEqual((previous / "shaders/unrelated.shader").read_bytes(), b"previous")

    def test_failed_replace_restores_original(self):
        self.pack()
        files = kit.read_kit(self.archive)
        self.dest.mkdir(parents=True)
        marker = self.dest / "local"
        marker.write_bytes(b"old")
        replace = kit.os.replace

        def fail_new(source, dest):
            if source.parent.name.startswith("aether-new-"):
                raise OSError("test failure")
            return replace(source, dest)

        with patch.object(kit.os, "replace", side_effect=fail_new), redirect_stdout(StringIO()):
            with self.assertRaises(OSError):
                kit.install(self.project, files)
        self.assertEqual(marker.read_bytes(), b"old")

    def test_incomplete_or_mismatched_package(self):
        self.pack(corrupt=kit.PREFIX + "shaders/painted.shader")
        with self.assertRaisesRegex(ValueError, "checksum"):
            kit.read_kit(self.archive)
        self.data["VERSION.txt"] = b"different"
        self.pack()
        with self.assertRaisesRegex(ValueError, "mixed"):
            kit.read_kit(self.archive)
        del self.data[kit.PREFIX + "shaders/.gdignore"]
        self.pack()
        with self.assertRaisesRegex(ValueError, "gdignore"):
            kit.read_kit(self.archive)

    def test_paths_and_resource_directories(self):
        self.data[kit.PREFIX + "../outside"] = b"bad"
        self.pack()
        with self.assertRaisesRegex(ValueError, "Unexpected path"):
            kit.read_kit(self.archive)
        self.dest.parent.mkdir()
        self.dest.symlink_to(self.project)
        with self.assertRaisesRegex(ValueError, "symlinks"):
            kit.install(self.project, {"foo": b"bar"})
        self.assertFalse((self.project / "foo").exists())


if __name__ == "__main__":
    main()
