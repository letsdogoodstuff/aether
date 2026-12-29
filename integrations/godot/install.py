"""Verify an Aether Godot archive and compare or install its complete add-on.

Use a trusted archive from pack.py. SHA256SUMS detects mixed or damaged files,
it does not authenticate the author. Checking is read-only.
"""
from argparse import ArgumentParser
from hashlib import sha256
import os
from pathlib import Path, PurePosixPath
import shutil
from tempfile import TemporaryDirectory, mkdtemp
from zipfile import ZipFile

PREFIX = "addons/aether/"
REQUIRED = {
    "aether.gdextension", "aether_view.gd", "aether_figure.gdshader",
    "bin/aether_godot.dylib", "shaders/.gdignore", "shaders/skin.shader",
    "shaders/painted.shader", "shaders/resolve.shader", "AETHER_VERSION.txt",
    "THIRD_PARTY.txt", "LICENSE.txt",
}


def read_kit(archive):
    with ZipFile(archive) as z:
        names = z.namelist()
        if len(names) != len(set(names)):
            raise ValueError("Duplicate member in kit")
        manifest = {}
        for line in z.read("SHA256SUMS").decode().splitlines():
            digest, name = line.split("  ", 1)
            path = PurePosixPath(name)
            if (path.is_absolute() or ".." in path.parts or str(path) != name
                    or "\\" in name or name in manifest):
                raise ValueError(f"Unexpected path {name!r}")
            manifest[name] = digest
        if set(names) != set(manifest) | {"SHA256SUMS"}:
            raise ValueError("Archive contents differ from the manifest")
        files = {}
        for name, digest in manifest.items():
            data = z.read(name)
            if sha256(data).hexdigest() != digest:
                raise ValueError(f"Invalid checksum for {name}")
            if name.startswith(PREFIX):
                files[name[len(PREFIX):]] = data
        missing = REQUIRED - set(files)
        if missing or files["AETHER_VERSION.txt"] != z.read("VERSION.txt"):
            raise ValueError(f"Incomplete or mixed kit. Missing {sorted(missing)}")
        return files


def compare(dest, files):
    mismatches = []
    for name, data in files.items():
        path = dest / name
        if not path.is_file() or path.read_bytes() != data:
            mismatches.append(name)
    for folder in ("bin", "shaders"):
        for path in (dest / folder).glob("*"):
            name = path.relative_to(dest).as_posix()
            if name not in files and path.suffix in {".shader", ".dylib"}:
                mismatches.append("obsolete " + name)
    return mismatches


def install(project, files):
    dest = project / PREFIX
    cache = project / ".godot"
    if dest.is_symlink() or dest.parent.is_symlink() or cache.is_symlink():
        raise ValueError("Use a local add-on folder, without symlinks")
    if dest.exists() and not dest.is_dir():
        raise ValueError(f"Not a directory: {dest}")
    if not compare(dest, files):
        return
    dest.parent.mkdir(parents=True, exist_ok=True)
    cache.mkdir(exist_ok=True)
    with TemporaryDirectory(prefix="aether-new-", dir=cache) as tmp:
        staged = Path(tmp) / "aether"
        for name, data in files.items():
            target = staged / name
            target.parent.mkdir(exist_ok=True, parents=True)
            target.write_bytes(data)
        # Keep the project's Godot resource IDs. No old shader package or
        # extension binary is copied to the incoming version.
        for path in dest.glob("*.uid"):
            if path.is_file() and not path.is_symlink() and path.stem in files:
                shutil.copy2(path, staged / path.name)
        if compare(staged, files):
            raise ValueError("Staging did not verify")
        previous = None
        if dest.exists():
            previous = Path(mkdtemp(prefix="aether-backup-", dir=cache)) / "aether"
            os.replace(dest, previous)
            print(f"Previous add-on preserved in {previous}")
        try:
            os.replace(staged, dest)
        except BaseException:
            if previous:
                os.replace(previous, dest)
            raise


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("project", type=Path, help="Folder containing project.godot")
    parser.add_argument("--install", action="store_true", help="Replace the add-on, with a backup")
    args = parser.parse_args()
    if not (args.project / "project.godot").is_file():
        parser.error("Choose the Godot project root")
    files = read_kit(args.archive)
    if args.install:
        install(args.project, files)
    differences = compare(args.project / PREFIX, files)
    if differences:
        raise SystemExit("Aether differs from the kit in " + ", ".join(differences))
    print(files["AETHER_VERSION.txt"].decode().strip())
    print(f"Verified all {len(files)} add-on files")


if __name__ == "__main__":
    main()
