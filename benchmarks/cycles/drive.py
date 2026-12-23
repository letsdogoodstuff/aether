"""Drive background Blender renders from outside: one image per process, each holding tools/heavy.sh.

    BPY benchmarks/cycles/drive.py preview [scene ...]         # one quick image per scene
    BPY benchmarks/cycles/drive.py reference cornell stage3    # resumable chunks, merged, with noise estimate

BPY is Blender's bundled Python (it has numpy and OpenImageIO).
"""
import argparse
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
BENCH = os.path.dirname(HERE)
ROOT = os.path.dirname(BENCH)
sys.path[:0] = [HERE, os.path.join(BENCH, "compare")]

BLENDER = os.environ.get("BLENDER", "/Applications/Blender.app/Contents/MacOS/Blender")
SCENES = os.path.join(BENCH, "out", "scenes")


def command(scene_json, out, **kw):
    cmd = [os.path.join(ROOT, "tools", "heavy.sh"), BLENDER, "--background", "--factory-startup",
           "--python-exit-code", "1", "--python", os.path.join(HERE, "render.py"), "--",
           "--scene", scene_json, "--out", out]
    for k, v in kw.items():
        if v is not None:
            cmd += ["--" + k, str(v)]
    return cmd


def render(scene_json, out, quiet=False, **kw):
    p = subprocess.run(command(scene_json, out, **kw), capture_output=True, text=True)
    line = next((l for l in p.stdout.splitlines() if l.startswith("RENDERED ")), None)
    if p.returncode or line is None:
        sys.stderr.write(p.stdout[-4000:] + p.stderr[-4000:])
        raise RuntimeError(f"render failed: {scene_json}")
    meta = json.loads(line[9:])
    if not quiet:
        print(f"{meta['scene']}:{meta['camera']} spp={meta['spp']} seed={meta['seed']} "
              f"render {meta['render_seconds']} s", flush=True)
    return meta


def is_current(out, scene_json):
    """True if the image exists and was rendered from exactly these scene files."""
    import hashlib
    try:
        meta = json.load(open(out + ".meta.json"))
    except OSError:
        return False
    doc = json.load(open(scene_json))
    h = hashlib.sha256()
    base = os.path.dirname(scene_json)
    for p in [scene_json, os.path.join(base, doc["geometry"])] + (
            [os.path.join(base, doc["sky"]["file"])] if doc["sky"].get("file") else []):
        h.update(open(p, "rb").read())
    renderer = hashlib.sha256(open(os.path.join(HERE, "render.py"), "rb").read()).hexdigest()
    return (os.path.exists(out) and meta["scene_sha256"] == h.hexdigest()
            and meta.get("renderer_sha256") == renderer)


def preview(names, spp):
    for name in names:
        scene_json = os.path.join(SCENES, name + ".json")
        for cam in json.load(open(scene_json))["cameras"]:
            suffix = "" if cam["name"] == "main" else "_" + cam["name"]
            out = os.path.join(BENCH, "out", "preview", name + suffix + ".exr")
            if not is_current(out, scene_json):
                render(scene_json, out, spp=spp, camera=cam["name"])


def reference(name, camera, chunks, chunk_spp, seconds):
    """Render chunk i with seed i+1 (skipping finished ones), then merge. Halves (even, odd) estimate noise."""
    import numpy as np
    import imageio as io
    import metrics
    scene_json = os.path.join(SCENES, name + ".json")
    doc = json.load(open(scene_json))
    camera = camera or doc["cameras"][0]["name"]
    folder = os.path.join(BENCH, "out", "reference", f"{name}_{camera}")
    os.makedirs(folder, exist_ok=True)
    plan = os.path.join(folder, "plan.json")
    if chunk_spp is None:
        if os.path.exists(plan):
            chunk_spp = json.load(open(plan))["chunk_spp"]
        else:  # calibrate so one lock hold takes about `seconds`
            probe = os.path.join(folder, "probe.exr")
            render(scene_json, probe, spp=32, camera=camera, seed=1000, quiet=True)  # warm kernel cache
            meta = render(scene_json, probe, spp=128, camera=camera, seed=1000)
            chunk_spp = max(64, int(128 * seconds / max(meta["render_seconds"], 0.1)) // 64 * 64)
    json.dump({"chunk_spp": chunk_spp}, open(plan, "w"))
    paths = []
    for i in range(chunks):
        out = os.path.join(folder, f"chunk_{i:03d}.exr")
        if not is_current(out, scene_json) or json.load(open(out + ".meta.json"))["spp"] != chunk_spp:
            render(scene_json, out, spp=chunk_spp, camera=camera, seed=i + 1)
        paths.append(out)
    halves, first = [0.0, 0.0], io.read(paths[0])
    for i, p in enumerate(paths):
        halves[i % 2] = halves[i % 2] + io.read_rgb(p)
    n = [len(paths[0::2]), len(paths[1::2])]
    mean = (halves[0] + halves[1]) / len(paths)
    merged = dict(first)
    for k, c in enumerate("RGB"):
        merged[c] = mean[..., k].astype(np.float32)
    out = os.path.join(BENCH, "out", "reference", f"{name}_{camera}.exr")
    io.write_exr(out, merged)
    info = {"scene": name, "camera": camera, "spp": chunk_spp * len(paths), "chunks": len(paths),
            "chunk_spp": chunk_spp, "scene_sha256": json.load(open(paths[0] + ".meta.json"))["scene_sha256"]}
    if n[1]:
        a, b = halves[0] / n[0], halves[1] / n[1]
        info["noise"] = metrics.noise_estimate(a, b, next(c for c in doc["cameras"] if c["name"] == camera)["exposure_multiplier"], n)
    json.dump(info, open(out + ".meta.json", "w"), indent=1)
    add_to_manifest([out, out + ".meta.json"])
    print(json.dumps(info))


def add_to_manifest(paths):
    import hashlib
    path = os.path.join(BENCH, "manifest.json")
    manifest = json.load(open(path)) if os.path.exists(path) else {}
    for p in paths:
        data = open(p, "rb").read()
        manifest[os.path.relpath(p, BENCH)] = {"sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data)}
    with open(path, "w") as f:
        json.dump(manifest, f, indent=1, sort_keys=True)
        f.write("\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["preview", "reference"])
    ap.add_argument("scenes", nargs="*")
    ap.add_argument("--spp", type=int, default=256, help="preview samples per pixel")
    ap.add_argument("--camera")
    ap.add_argument("--chunks", type=int, default=8)
    ap.add_argument("--chunk-spp", type=int)
    ap.add_argument("--seconds", type=float, default=45.0, help="target time per chunk when calibrating")
    a = ap.parse_args()
    if a.mode == "preview":
        sys.path.insert(0, os.path.join(BENCH, "gen"))
        import scenes as registry
        preview(a.scenes or list(registry.SCENES), a.spp)
    else:
        for name in a.scenes or ["cornell", "stage3"]:
            reference(name, a.camera, a.chunks, a.chunk_spp, a.seconds)


if __name__ == "__main__":
    main()
