"""Package a local Godot build for another project, without creator paths or imports."""
from hashlib import sha256
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

import install
import kit_build

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BUILD = Path(os.environ.get("AETHER_BUILD", ROOT / "build" / "release")).resolve()


def notices():
    """Use the actual build inputs. The linker's dead stripping may omit some code."""
    cache = (BUILD / "CMakeCache.txt").read_text().splitlines()
    cpp = Path(next(k.split("=", 1)[1] for k in cache if k.startswith("AETHER_GODOT:")))
    files = {"godot-cpp": cpp / "LICENSE.md"}
    for name in ("bc7enc", "ozz", "yyjson", "entt", "stb", "fastgltf", "meshoptimizer"):
        files[name] = next((BUILD / "_deps" / (name + "-src")).glob("LICENSE*"))
    text = [f"{name}\n{file.read_text().strip()}" for name, file in files.items()]
    for title, file in (
        ("Godot GDExtension", cpp / "gdextension/gdextension_interface.h"),
        ("MikkTSpace", BUILD / "_deps/mikktspace-src/mikktspace.h"),
    ):
        text.append(title + "\n" + file.read_text().split("#", 1)[0].strip())
    return "\n\n".join(text) + "\n"


def main(dest):
    dest = Path(dest).absolute()
    commit = subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=ROOT, text=True
    ).strip()
    with tempfile.TemporaryDirectory(prefix="aether-kit-") as tmp:
        folder = Path(tmp)
        addon = folder / "addons/aether"
        install.check_inputs(ROOT, commit)
        stamp = kit_build.stage(ROOT, BUILD, addon)
        (folder / kit_build.STAMP).write_bytes(stamp)
        for guide in ("README.md", "PACKAGING.md"):
            (folder / guide).write_bytes((HERE / guide).read_bytes())
        (addon / "LICENSE.txt").write_bytes((ROOT / "LICENSE").read_bytes())
        (addon / "THIRD_PARTY.txt").write_text(notices())
        (folder / "VERSION.txt").write_text(
            "Aether for Godot 4.8 / Forward+ / Metal / macOS 26+ arm64\n"
            "Checkout at packaging: " + commit + "\n"
        )
        (addon / "AETHER_VERSION.txt").write_bytes((folder / "VERSION.txt").read_bytes())
        # Recheck the staged scripts and pin before creating the archive.
        install.check_source({p.name: p.read_bytes() for p in addon.iterdir() if p.is_file()}, ROOT)
        entries = sorted(p for p in folder.rglob("*") if p.is_file())
        for path in entries:
            if path.suffix in (".dylib", ".shader") and os.fsencode(ROOT) in path.read_bytes():
                raise ValueError(f"Rebuild {path.name} without local checkout paths")
        sums = "".join(f"{sha256(p.read_bytes()).hexdigest()}  {p.relative_to(folder)}\n"
                       for p in entries)
        (folder / "SHA256SUMS").write_text(sums)
        # Exclusive creation protects a previously tested kit.
        with zipfile.ZipFile(dest, "x", compression=zipfile.ZIP_DEFLATED) as archive:
            for path in entries + [folder / "SHA256SUMS"]:
                archive.write(path, path.relative_to(folder))
        print(f"{dest} ({dest.stat().st_size:,} bytes)")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("Usage: python3 integrations/godot/pack.py new-kit.zip")
    try:
        main(sys.argv[1])
    except (OSError, ValueError) as exc:
        sys.exit(str(exc))
