"""Verify an Aether Godot archive and compare or install its complete add-on.

Use a trusted archive from pack.py. SHA256SUMS detects mixed or damaged files,
it does not authenticate the author. Checking is read-only.
"""
from argparse import ArgumentParser
from hashlib import sha256
import os
import re
import subprocess
from pathlib import Path, PurePosixPath
import shutil
from tempfile import TemporaryDirectory, mkdtemp
from zipfile import ZipFile

import kit_build

PREFIX = "addons/aether/"
REQUIRED = {
    "aether.gdextension", "aether_view.gd", "aether_figure.gdshader",
    "bin/aether_godot.dylib", "shaders/.gdignore", "shaders/skin.shader",
    "shaders/painted.shader", "shaders/resolve.shader", "AETHER_VERSION.txt",
    "THIRD_PARTY.txt", "LICENSE.txt",
}


def read_kit(archive, *, source=None):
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
        if kit_build.STAMP in manifest:
            hashes = {name: sha256(data).hexdigest() for name, data in files.items()
                      if name.startswith("bin/") or name.startswith("shaders/") and name.endswith(".shader")}
            kit_build.verify(z.read(kit_build.STAMP), hashes, source)
        elif source is not None:
            raise ValueError("Legacy kit without a native build record. Use ordinary verification "
                             "or rebuild and package Aether before checking --source.")
        if source is not None:
            check_source(files, source)
        return files


def check_inputs(root, commit):
    """Packaging must not claim a revision for pending renderer or add-on edits."""
    git = ["git", "-C", str(root)]
    paths = [*kit_build.NATIVE, "integrations/godot/addon"]
    changes = subprocess.check_output(git + ["diff", "--name-only", commit, "--", *paths], text=True)
    new = subprocess.check_output(git + ["ls-files", "--others", "--exclude-standard", "--",
                                        *kit_build.NATIVE], text=True)
    if changes or new:
        raise ValueError("Build inputs differ from the kit revision:\n" + (changes + new).strip())


def check_source(files, root):
    """Check the pin and the developer's source tree, without requiring a build."""
    rev = re.search(rb"^Checkout at packaging: ([a-f0-9]{40})$",
                    files["AETHER_VERSION.txt"], re.MULTILINE)
    if not rev:
        raise ValueError("The package has no full Aether commit")
    commit = rev.group(1).decode()
    git = ["git", "-C", str(root)]
    if subprocess.run(git + ["merge-base", "--is-ancestor", commit, "HEAD"]).returncode:
        raise ValueError(f"Package revision {commit} is not in this Aether branch")
    # A host can move past the kit for unrelated documentation, integrations
    # or tests. A changed renderer, bindings or shader requires a fresh kit.
    check_inputs(root, commit)
    for path in (root / "integrations/godot/addon").iterdir():
        if path.suffix in (".gd", ".gdextension", ".gdshader") and files.get(path.name) != path.read_bytes():
            raise ValueError(f"Kit differs from Aether source in {path.name}")
    print("Source checked against Aether " + commit[:12])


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
    parser.add_argument("--source", action="store_true",
                        help="Require a build record and compare it with this Aether Git checkout")
    args = parser.parse_args()
    if not (args.project / "project.godot").is_file():
        parser.error("Choose the Godot project root")
    try:
        files = read_kit(args.archive, source=kit_build.ROOT if args.source else None)
    except (KeyError, ValueError) as error:
        parser.error(str(error))
    if args.install:
        install(args.project, files)
    differences = compare(args.project / PREFIX, files)
    if differences:
        raise SystemExit("Aether differs from the kit in " + ", ".join(differences))
    print(files["AETHER_VERSION.txt"].decode().strip())
    print(f"Verified all {len(files)} add-on files")


if __name__ == "__main__":
    main()
