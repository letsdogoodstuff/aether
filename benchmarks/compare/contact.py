"""Contact sheets from the preview renders: beauty with measurement regions, normals and albedo.

    BPY benchmarks/compare/contact.py
"""
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
BENCH = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import draw  # noqa: E402
import imageio as io  # noqa: E402
import metrics as M  # noqa: E402


def panels(name, camera):
    doc = json.load(open(os.path.join(BENCH, "out", "scenes", name + ".json")))
    suffix = "" if camera == "main" else "_" + camera
    ch = io.read(os.path.join(BENCH, "out", "preview", name + suffix + ".exr"))
    cam = next(c for c in doc["cameras"] if c["name"] == camera)
    beauty = M.tonemap(io.rgb(ch), cam["exposure_multiplier"])
    rois = beauty.copy()
    for r in doc["regions"]:
        if r["camera"] == camera:
            draw.outline(rois, r["polygon"])
    label = f"{name}{suffix} EV{cam['ev100']:g}"
    normal = np.stack([ch["normal." + c] for c in "XYZ"], -1) * 0.5 + 0.5
    albedo = np.clip(io.rgb(ch, "albedo."), 0, 1) ** (1 / 2.2)
    return (draw.labelled(beauty, label), draw.labelled(rois, label + " regions"),
            draw.labelled(normal, "normal"), draw.labelled(albedo, "albedo"))


def references():
    """The merged references that exist, tone mapped, labelled with their sample counts."""
    tiles = []
    for name, camera in (("cornell", "main"), ("stage3", "main"), ("stage3", "room_b")):
        path = os.path.join(BENCH, "out", "reference", f"{name}_{camera}.exr")
        if not os.path.exists(path):
            continue
        doc = json.load(open(os.path.join(BENCH, "out", "scenes", name + ".json")))
        cam = next(c for c in doc["cameras"] if c["name"] == camera)
        spp = json.load(open(path + ".meta.json"))["spp"]
        tiles.append(draw.labelled(M.tonemap(io.read_rgb(path), cam["exposure_multiplier"]),
                                   f"{name} {camera} {spp} spp"))
    if tiles:
        io.write_png(os.path.join(BENCH, "images", "references.png"), draw.grid(tiles, 1))


def main():
    images = os.path.join(BENCH, "images")
    views = [("cornell", "main"), ("window_room", "main"), ("emissive_room", "main"), ("glossy_room", "main"),
             ("offscreen_emitter", "main"), ("furniture_room", "main"), ("furnace", "main"), ("outdoor", "main"),
             ("stage3", "main"), ("stage3", "room_b"), ("stage3_overlap", "main"), ("stage3_sealed", "main")]
    all_panels = {v: panels(*v) for v in views}
    io.write_png(os.path.join(images, "contact_beauty.png"),
                 draw.grid([all_panels[v][0] for v in views], 3))
    for part, chunk in (("controlled", views[:6]), ("other", views[6:])):
        io.write_png(os.path.join(images, f"contact_buffers_{part}.png"),
                     draw.grid([draw.downscale(p, 2) for v in chunk
                                for p in all_panels[v][1:]], 3))
    references()


if __name__ == "__main__":
    main()
