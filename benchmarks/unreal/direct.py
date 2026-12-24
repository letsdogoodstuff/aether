"""Direct light alone on one region: the path tracer's analytic layers (point lights and sun), our "direct" buffer and
the closed form of the lamp. python3 direct.py GATE_DIR REFERENCE.exr SCENE.json CAMERA REGION [OURS_direct.exr OURS_hdr.exr]"""
import json
import math
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, HERE)
import evaluate as E  # noqa: E402

LUMA = np.array([0.2126, 0.7152, 0.0722])


def main(gate_dir, reference, scene, camera, region, ours=None, ours_hdr=None):
    E.load(gate_dir)
    M, io = E.M, E.io
    with open(scene) as f:
        doc = json.load(f)
    ch = io.read(reference)
    depth = ch["depth.Z"].astype(np.float64)
    h, w = depth.shape
    mask = M.polygon_mask(next(r for r in E.regions_of(doc, camera) if r["name"] == region)["polygon"], h, w)
    cam = next(c for c in doc["cameras"] if c["name"] == camera)
    eye = np.array(cam["position"])
    forward = np.array(cam["target"]) - eye
    forward /= np.linalg.norm(forward)
    right = np.cross(forward, cam["up"])
    right /= np.linalg.norm(right)
    up = np.cross(right, forward)
    ys, xs = np.nonzero(mask)
    t = math.tan(math.radians(cam["vfov_deg"]) / 2)
    ray = forward + np.outer(((xs + 0.5) / w * 2 - 1) * t * w / h, right) + np.outer((1 - (ys + 0.5) / h * 2) * t, up)
    normal = np.stack([ch["normal." + c] for c in "XYZ"], -1)[ys, xs].astype(np.float64)
    normal /= np.linalg.norm(normal, axis=1)[:, None]
    # is the depth along the ray or along the view axis? the region is one flat wall, so the right one puts it in a plane
    choices = {}
    for name, direction in (("along the ray", ray / np.linalg.norm(ray, axis=1)[:, None]), ("along the view axis", ray)):
        p = eye + direction * depth[ys, xs][:, None]
        choices[name] = ((p @ normal.mean(axis=0)).std(), p)
    name = min(choices, key=lambda k: choices[k][0])
    flatness, p = choices[name]
    lamp = next(l for l in doc["lights"] if l["type"] == "point")
    to = np.array(lamp["position"]) - p
    distance = np.linalg.norm(to, axis=1)
    cosine = np.clip((to * normal).sum(axis=1) / distance, 0, 1)
    intensity = lamp["lumens"] / (4 * math.pi) * np.array(lamp["color"])
    irradiance = intensity[None, :] * (cosine / distance ** 2)[:, None]
    albedo = io.rgb(ch, "albedo.")[ys, xs]
    closed = albedo / math.pi * irradiance
    luma = lambda v: float((v @ LUMA).mean())
    print(f"{region} {camera}: {mask.sum()} pixels; depth is {name} (plane spread {flatness * 1000:.1f} mm)")
    print(f"  position {p.mean(axis=0).round(2)}, normal {normal.mean(axis=0).round(2)}, to the lamp {distance.mean():.3f} m "
          f"({distance.min():.3f} to {distance.max():.3f}), angle to the normal {math.degrees(math.acos(cosine.mean())):.1f} deg")
    print(f"  albedo {albedo.mean(axis=0).round(3)}; irradiance {luma(irradiance):.1f} lx")
    analytic_d, analytic_s = io.rgb(ch, "analytic_diffuse.")[ys, xs], io.rgb(ch, "analytic_specular.")[ys, xs]
    total = io.rgb(ch)[ys, xs]
    print(f"  closed form, Lambert       {luma(closed):8.3f} nits")
    print(f"  path tracer lamp + sun     {luma(analytic_d + analytic_s):8.3f} nits (diffuse {luma(analytic_d):.3f}, specular {luma(analytic_s):.3f}); "
          f"diffuse / closed form {luma(analytic_d) / luma(closed):.3f}")
    print(f"  path tracer, all light     {luma(total):8.3f} nits")
    if ours:
        mine = io.read_rgb(ours)[ys, xs]
        print(f"  AETHER direct buffer       {luma(mine):8.3f} nits; / path tracer lamp + sun {luma(mine) / luma(analytic_d + analytic_s):.3f}")
    if ours_hdr:
        print(f"  AETHER, all light          {luma(io.read_rgb(ours_hdr)[ys, xs]):8.3f} nits")


if __name__ == "__main__":
    main(*sys.argv[1:])
