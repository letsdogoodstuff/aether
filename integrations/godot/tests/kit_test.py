"""Disk-only installation tests. No Godot, git history or GPU required."""
from contextlib import redirect_stdout
from hashlib import sha256
from io import StringIO
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
from unittest import TestCase, main, skipUnless
from unittest.mock import patch
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import install as kit
import kit_build as build
import pack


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

    def test_legacy_kits_require_repack_only_for_source_check(self):
        self.pack()
        self.assertIn("aether_view.gd", kit.read_kit(self.archive))
        with self.assertRaisesRegex(ValueError, "Legacy kit"):
            kit.read_kit(self.archive, source=self.project)


class BuildRecordTest(TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "a checkout"
        self.out = self.root / "build/alternate"
        self.dest = self.root.parent / "staged/addons/aether"
        (self.root / "shaders").mkdir(parents=True)
        (self.root / "shaders/resolve.slang").write_text("renderer source")
        self.here = self.root / "integrations/godot"
        (self.here / "addon").mkdir(parents=True)
        (self.here / "aether_godot.mm").write_text("binding source")
        for name in build.SCRIPTS:
            (self.here / "addon" / name).write_text(name)
        (self.out / "godot").mkdir(parents=True)
        (self.out / "shaders").mkdir()
        self.library = self.out / "godot/aether_godot.dylib"
        self.library.write_bytes(b"test library")
        self.packages = self.out / "godot/packages.txt"
        paths = []
        for shader in ("skin", "painted", "resolve", "direct_maps_plain", "direct_rays_plain", "other"):
            path = self.out / "shaders" / (shader + ".shader")
            path.write_bytes(shader.encode())
            paths.append(str(path))
        self.packages.write_text("\n".join(paths) + "\n")
        self.record = self.out / "godot" / build.STAMP
        build.prepare(self.root, self.out)
        build.record(self.root, self.out)

    def stage(self):
        return build.stage(self.root, self.out, self.dest)

    def test_reject_missing_build_record(self):
        self.record.unlink()
        with self.assertRaisesRegex(ValueError, "Rebuild"):
            self.stage()
        self.assertFalse(self.dest.exists())

    def test_reject_swapped_binary_shader_and_partial_package_list(self):
        for path in (self.library, self.out / "shaders/resolve.shader", self.packages):
            with self.subTest(path=path):
                original = path.read_bytes()
                path.write_bytes(original.rsplit(b"\n", 2)[0] if path == self.packages else b"older output")
                with self.assertRaisesRegex(ValueError, "linked build"):
                    self.stage()
                self.assertFalse(self.dest.exists())
                path.write_bytes(original)

    def test_reject_changed_inputs_including_edits_during_build(self):
        original = self.record.read_bytes()
        for path in (self.root / "shaders/resolve.slang", self.here / "aether_godot.mm"):
            data = path.read_bytes()
            path.write_bytes(b"updated")
            with self.assertRaisesRegex(ValueError, "during the build"):
                build.record(self.root, self.out)
            with self.assertRaisesRegex(ValueError, "native sources"):
                self.stage()
            self.assertEqual(self.record.read_bytes(), original)
            path.write_bytes(data)

    def test_script_only_iteration_and_repeatability(self):
        old = self.record.read_bytes()
        (self.here / "addon/aether_view.gd").write_text("in progress")
        (self.out / "shaders/developer.shader").write_text("unlisted")
        build.prepare(self.root, self.out)
        build.record(self.root, self.out)
        self.assertEqual(self.stage(), old)
        self.assertNotIn(bytes(self.root), old)
        self.assertEqual((self.dest / "aether_view.gd").read_text(), "in progress")
        self.assertFalse((self.dest / "shaders/developer.shader").exists())
        self.assertTrue((self.dest / "shaders/.gdignore").exists())
        with self.assertRaisesRegex(ValueError, "Refusing"):
            self.stage()

    @skipUnless(shutil.which("git"), "Source validation requires Git")
    def test_package_remote_checkout_and_source_changes(self):
        def git(root, *args):
            subprocess.run(["git", "-C", root, "-c", "user.name=Kit test",
                            "-c", "user.email=kit@example.invalid", "-c", "commit.gpgSign=false", *args],
                           check=True, stdout=subprocess.DEVNULL)

        archive = self.root.parent / "portable.zip"
        (self.here / "README.md").write_text("guide")
        (self.here / "PACKAGING.md").write_text("verification")
        (self.root / "LICENSE").write_text("fixture")
        git(self.root, "init", "-q")
        git(self.root, "add", "integrations", "shaders", "LICENSE")
        git(self.root, "commit", "-qm", "Native renderer")
        with patch.multiple(pack, ROOT=self.root, BUILD=self.out, HERE=self.here), \
                patch.object(pack, "notices", return_value="fixture"), redirect_stdout(StringIO()):
            pack.main(archive)
            with ZipFile(archive) as bundle:
                self.assertEqual(bundle.read("PACKAGING.md"), b"verification")
            other = self.root.parent / "second checkout"
            git(self.root, "clone", "-q", "--local", str(self.root), str(other))
            self.assertFalse((other / "build").exists())
            self.assertIn("aether_view.gd", kit.read_kit(archive, source=other))
            git(other, "checkout", "-qb", "another-branch")
            (other / "README.md").write_text("only documentation")
            git(other, "add", "README.md")
            git(other, "commit", "-qm", "Newer documentation")
            self.assertIn("aether_view.gd", kit.read_kit(archive, source=other))
            (other / "shaders/resolve.slang").write_text("newer")
            with self.assertRaisesRegex(ValueError, "native sources"):
                kit.read_kit(archive, source=other)
            (self.here / "addon/aether_view.gd").write_text("uncommitted")
            with self.assertRaisesRegex(ValueError, "revision"):
                pack.main(self.root.parent / "dirty.zip")
            git(self.root, "add", "integrations")
            (self.root / "shaders/resolve.slang").write_text("changed after link")
            git(self.root, "add", "shaders")
            git(self.root, "commit", "-qm", "Change native input")
            with self.assertRaisesRegex(ValueError, "native sources"):
                pack.main(self.root.parent / "stale.zip")
            self.assertFalse((self.root.parent / "stale.zip").exists())


if __name__ == "__main__":
    main()
