"""Record native Godot outputs at link time and verify them before staging."""
from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parents[2]
STAMP = "AETHER_BUILD.json"
SCRIPTS = ("aether.gdextension", "aether_view.gd", "aether_figure.gdshader")
NATIVE = ("CMakeLists.txt", "cmake", "engine", "shaders", "integrations/godot/*.mm",
          "integrations/godot/*.h", "integrations/godot/profile.json", "integrations/godot/CMakeLists.txt")
REBUILD = "Rebuild the aether_godot target before staging."


def inputs(root):
    # Hash relative names as well as bytes. Independent of mtimes, absolute
    # paths, branches and unrelated commits. No Git needed for a local build.
    files = []
    for pattern in NATIVE:
        for path in root.glob(pattern):
            files.extend(path.rglob("*") if path.is_dir() else [path])
    digest = sha256()
    for path in sorted(files):
        name = path.relative_to(root)
        if path.is_file() and not any(p.startswith(".") or p == "__pycache__" for p in name.parts):
            digest.update(name.as_posix().encode() + b"\0" + sha256(path.read_bytes()).digest())
    return digest.hexdigest()


def prepare(root, build):
    # Ninja restats byproducts. Leave the file untouched when nothing changed.
    path = build / "godot/inputs.sha256"
    value = inputs(root)
    if not path.exists() or path.read_text() != value:
        path.write_text(value)


def outputs(build):
    paths = {"bin/aether_godot.dylib": build / "godot/aether_godot.dylib"}
    for line in (build / "godot/packages.txt").read_text().splitlines():
        path = Path(line)
        key = "shaders/" + path.name
        if path.parent.resolve() != (build / "shaders").resolve() or path.suffix != ".shader" or key in paths:
            raise ValueError(f"Invalid shader list entry: {line!r}")
        paths[key] = path
    for name in ("skin", "painted", "resolve", "direct_maps_plain", "direct_rays_plain"):
        if f"shaders/{name}.shader" not in paths:
            raise ValueError(f"Missing {name}.shader in renderer shader list. {REBUILD}")
    for path in paths.values():
        if not path.is_file() or not path.stat().st_size:
            raise ValueError(f"Missing or empty output {path}. {REBUILD}")
    return paths


def record(root, build):
    # Called by POST_BUILD only, never by the packager or installer.
    source = (build / "godot/inputs.sha256").read_text()
    hashes = {name: sha256(path.read_bytes()).hexdigest() for name, path in outputs(build).items()}
    if source != inputs(root):
        raise ValueError("Native sources changed during the build. " + REBUILD)
    stamp = {"schema": 1, "inputs_sha256": source, "outputs": hashes}
    path = build / "godot" / STAMP
    tmp = path.with_suffix(".tmp")
    tmp.write_text(json.dumps(stamp, sort_keys=True, indent=2) + "\n")
    tmp.replace(path)


def verify(stamp, hashes, root=None):
    info = json.loads(stamp)
    if not isinstance(info, dict) or info.get("schema") != 1:
        raise ValueError("Unknown Godot native build record")
    if info.get("outputs") != hashes:
        raise ValueError("The library or shader set differs from the linked build. " + REBUILD)
    if root is not None and info.get("inputs_sha256") != inputs(root):
        raise ValueError("The native sources differ from the linked build. " + REBUILD)


def stage(root, build, dest):
    if dest.exists() or dest.is_symlink():
        raise ValueError(f"Choose a new destination. Refusing to replace {dest}")
    path = build / "godot" / STAMP
    if not path.is_file():
        raise ValueError("No native Godot build record. " + REBUILD)
    stamp = path.read_bytes()
    paths = outputs(build)
    # Verify the exact bytes that will be written, even if the build tree
    # changes concurrently. Never re-stamp a build when packaging a kit.
    files = {key: p.read_bytes() for key, p in paths.items()}
    verify(stamp, {k: sha256(v).hexdigest() for k, v in files.items()}, root)
    dest.mkdir(parents=True)
    (dest / "bin").mkdir()
    (dest / "shaders").mkdir()
    for name in SCRIPTS:
        shutil.copyfile(root / "integrations/godot/addon" / name, dest / name)
    for key, contents in files.items():
        (dest / key).write_bytes(contents)
    (dest / "shaders/.gdignore").touch()
    return stamp


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("inputs", "record", "stage"))
    parser.add_argument("build", type=Path)
    parser.add_argument("destination", type=Path, nargs="?")
    args = parser.parse_args()
    try:
        if args.operation == "stage":
            if not args.destination:
                parser.error("Supply an empty staging destination")
            stage(ROOT, args.build, args.destination)
            print(f"Staged Aether at {args.destination}")
        elif args.operation == "record":
            record(ROOT, args.build)
        else:
            prepare(ROOT, args.build)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
