"""Check Cycles (scene setup, units, camera, sky) against closed-form answers.

    BPY benchmarks/compare/analytic_check.py [--render]
"""
import argparse
import json
import math
import os
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
BENCH = os.path.dirname(HERE)
sys.path[:0] = [HERE, os.path.join(BENCH, "gen"), os.path.join(BENCH, "cycles")]
import imageio as io  # noqa: E402
import scene as S  # noqa: E402
import drive  # noqa: E402

LUMA = np.array([0.2126, 0.7152, 0.0722])
SRC = os.path.join(BENCH, "out", "analytic")
OUT = os.path.join(BENCH, "out", "analytic_renders")
RHO = 0.5
CASES = [("an_point", "main", 64), ("an_rect", "main", 1024), ("an_sun", "main", 64),
         ("an_emissive", "main", 1024), ("an_furnace", "main", 1024), ("an_sky", "fwd", 16),
         ("an_sky", "right", 16), ("an_sky", "back_up", 16)]


def pixel_rays(cam, w, h):
    r, u, f = (np.array(v) for v in S.camera_basis(cam))
    t = math.tan(math.radians(cam["vfov_deg"]) / 2)
    x = ((np.arange(w) + 0.5) / w * 2 - 1) * t * w / h
    y = (1 - (np.arange(h) + 0.5) / h * 2) * t
    return f + x[None, :, None] * r + y[:, None, None] * u  # planar depth 1 per unit of this vector


def plane_points(cam, w, h):
    d = pixel_rays(cam, w, h)
    depth = -cam["position"][1] / d[..., 1]
    return np.array(cam["position"]) + d * depth[..., None], depth


def rect_corners(light):
    n = np.array(S.M.norm(light["direction"]))
    up = np.array(light["up"], float)
    up = up - n * up.dot(n)
    up /= np.linalg.norm(up)
    side = np.cross(up, n)
    c = np.array(light["position"], float)
    hw, hh = light["width"] / 2, light["height"] / 2
    return [c + side * a * hw + up * b * hh for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1))], n


def polygon_irradiance(points, verts, emit_normal, radiance, normal=(0, 1, 0)):
    """Lambert's contour formula: irradiance from a uniform polygonal emitter wholly above the receiver horizon."""
    v = [(q - points) / np.linalg.norm(q - points, axis=-1, keepdims=True) for q in verts]
    total = 0.0
    for a, b in zip(v, v[1:] + v[:1]):
        cr = np.cross(a, b)
        length = np.linalg.norm(cr, axis=-1)
        angle = np.arctan2(length, np.sum(a * b, axis=-1))
        total = total + angle * (cr @ np.array(normal)) / np.maximum(length, 1e-30)
    front = ((points - verts[0]) @ emit_normal) > 0
    return np.where(front[..., None], np.abs(total)[..., None] / 2 * np.array(radiance), 0.0)


def expected(name, cam, doc, w, h):
    lights = doc["lights"]
    if name == "an_point":
        p, _ = plane_points(cam, w, h)
        L = lights[0]
        d = np.array(L["position"]) - p
        r2 = np.sum(d * d, axis=-1)
        e = L["candela"] * d[..., 1] / r2 ** 1.5
        return RHO / math.pi * e[..., None] * np.array(L["color"])
    if name == "an_sun":
        L = lights[0]
        e = L["illuminance_lux"] * L["direction_to_sun"][1]
        return np.broadcast_to(RHO / math.pi * e * np.array(L["color"]), (h, w, 3))
    if name == "an_rect":
        p, _ = plane_points(cam, w, h)
        total = 0
        for L in lights:
            verts, n = rect_corners(L)
            total = total + polygon_irradiance(p, verts, n, np.array(L["color"]) * L["luminance_nits"])
        return RHO / math.pi * total
    if name == "an_emissive":  # camera under the emitter looks at the floor
        p, _ = plane_points(cam, w, h)
        verts = [np.array(v, float) for v in ((-0.4, 1.2, -0.3), (0.4, 1.2, -0.3), (0.4, 1.2, 0.3), (-0.4, 1.2, 0.3))]
        nits = doc["materials"]["glow"]["emissive_nits"]
        return RHO / math.pi * polygon_irradiance(p, verts, np.array((0, -1.0, 0)), nits)
    if name == "an_sky":
        d = pixel_rays(cam, w, h)
        d = d / np.linalg.norm(d, axis=-1, keepdims=True)
        u = 0.5 + np.arctan2(d[..., 0], -d[..., 2]) / (2 * math.pi)
        v = np.arccos(d[..., 1]) / math.pi
        # map texel (i, j) holds 100 + 800 i/256, 100 + 800 j/128 at its centre
        return np.stack([100 + 800 * (u * 256 - 0.5) / 256, 100 + 800 * (v * 128 - 0.5) / 128,
                         np.full_like(u, 400.0)], axis=-1)
    raise KeyError(name)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--render", action="store_true", help="render even if the image exists")
    args = ap.parse_args()
    results, ok = [], True

    def record(case, what, measured, limit):
        nonlocal ok
        passed = measured <= limit
        ok &= bool(passed)
        results.append((case, what, float(measured), limit, bool(passed)))
        print(f"{'PASS' if passed else 'FAIL'} {case:18s} {what:42s} {measured:.5f} (limit {limit})")

    for name, camera, spp in CASES:
        path = os.path.join(OUT, f"{name}_{camera}.exr")
        scene_json = os.path.join(SRC, name + ".json")
        if args.render or not drive.is_current(path, scene_json):
            drive.render(scene_json, path, spp=spp, camera=camera, quiet=True)
        doc = json.load(open(scene_json))
        cam = next(c for c in doc["cameras"] if c["name"] == camera)
        ch = io.read(path)
        img = io.rgb(ch)
        h, w = img.shape[:2]
        key = f"{name}:{camera}"
        if name == "an_furnace":
            d = pixel_rays(cam, w, h)
            t = math.tan(math.radians(cam["vfov_deg"]) / 2)
            yy, xx = np.mgrid[0:h, 0:w]
            for n, i, want, limit in (("white", -1, 1000.0, 0.003),  # neighbours at under 1000 nits occlude about 0.2 %
                                       ("grey", 0, 500.0, 0.005),
                                      ("metal", 1, 800.0, 0.005)):
                u, v = S.project(cam, (i * 3.0, 0, 0))
                rad = 0.3 / 9.0 / t * h / 2 * 0.6  # inner 60 % of the disc
                mask = (xx + 0.5 - u * w) ** 2 + (yy + 0.5 - v * h) ** 2 < rad ** 2
                mean = img[mask].mean(axis=0)
                record(key, f"{n} sphere {mean[0]:.2f} vs {want:.0f} nits, rel. error",
                       abs(mean[0] / want - 1), limit)
            u, v = S.project(cam, (0, -1.5, 0))
            mask = (xx + 0.5 - u * w) ** 2 + (yy + 0.5 - v * h) ** 2 < (0.3 / 9.0 / t * h / 2 * 0.25) ** 2
            mean = img[mask].mean(axis=0)
            record(key, f"plastic centre {mean[0]:.2f} vs 540 nits (F0 .04)", abs(mean[0] / 540 - 1), 0.005)
            record(key, "background 1000 nits, max rel. error", np.abs(img[:20, :20] / 1000 - 1).max(), 1e-4)
            continue
        want = expected(name, cam, doc, w, h)
        yw, yg = want @ LUMA, img @ LUMA
        bias = abs(yg.mean() / yw.mean() - 1)
        channel = np.abs(img.mean((0, 1)) / want.mean((0, 1)) - 1).max()
        # median absolute relative error: insensitive to Monte Carlo noise, catches falloff and placement errors
        median = np.median(np.abs(img - want) / np.maximum(want, 1e-6))
        record(key, "mean luminance relative error", bias, 0.002)
        record(key, "worst channel mean relative error", channel, 0.003)
        record(key, "median per-pixel relative error", median, 0.01)
        if name in ("an_point", "an_rect", "an_sun"):
            _, depth = plane_points(cam, w, h)
            record(key, "planar depth max relative error", np.abs(ch["depth.Z"] / depth - 1).max(), 0.005)
            record(key, "normal max error from +Y",
                   np.abs(np.stack([ch["normal." + a] for a in "XYZ"], -1) - (0, 1, 0)).max(), 1e-4)
            record(key, "albedo max error", np.abs(io.rgb(ch, "albedo.") - RHO).max(), 1e-5)
    with open(os.path.join(OUT, "results.json"), "w") as f:
        json.dump([dict(zip(("case", "check", "measured", "limit", "passed"), r)) for r in results], f, indent=1)
    print("ALL PASS" if ok else "FAILURES")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
