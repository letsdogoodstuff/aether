"""Write every benchmark scene (GLB + JSON + sky) and a manifest of SHA-256 hashes.

    python3 benchmarks/gen/generate.py [scene ...]
"""
import gc
import hashlib
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import analytic  # noqa: E402
import scenes  # noqa: E402

BENCH = os.path.dirname(HERE)
OUT = os.path.join(BENCH, "out", "scenes")


def main(names):
    registry = {**scenes.SCENES, **analytic.SCENES}
    names = names or list(registry)
    gc.disable()
    manifest_path = os.path.join(BENCH, "manifest.json")
    manifest = json.load(open(manifest_path)) if os.path.exists(manifest_path) else {}
    for name in names:
        out = os.path.join(BENCH, "out", "analytic") if name in analytic.SCENES else OUT
        doc = registry[name]().write(out)
        files = [name + ".glb", name + ".json"] + ([doc["sky"]["file"]] if doc["sky"].get("file") else [])
        for f in files:
            data = open(os.path.join(out, f), "rb").read()
            manifest[os.path.relpath(os.path.join(out, f), BENCH)] = {
                "sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data)}
        st = doc["statistics"]
        print(f"{name}: {st['objects']} objects, {st['unique_triangles']} unique / "
              f"{st['instanced_triangles']} instanced triangles")
        gc.collect()
    with open(manifest_path, "w") as f:
        json.dump(manifest, f, indent=1, sort_keys=True)
        f.write("\n")


if __name__ == "__main__":
    main(sys.argv[1:])
