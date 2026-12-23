"""Compare a test render against a reference.

    BPY benchmarks/compare/compare.py image --scene S.json --ref R.exr --test T.exr --out DIR [--camera main]
    BPY benchmarks/compare/compare.py sequence --scene S.json --frames 'dir/*.exr' [--ref R.exr] --out DIR
"""
import argparse
import glob
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import draw  # noqa: E402
import imageio as io  # noqa: E402
import metrics as M  # noqa: E402


def exposure_of(doc, camera):
    return next(c for c in doc["cameras"] if c["name"] == camera)["exposure_multiplier"]


def regions_for(doc, camera, h, w):
    return {r["name"]: M.polygon_mask(r["polygon"], h, w) for r in doc["regions"] if r["camera"] == camera}


def geometry_agreement(test, ref):
    """Depth, normal and albedo differences: check these before judging lighting."""
    out = {}
    if "depth.Z" in test and "depth.Z" in ref:
        a, b = test["depth.Z"], ref["depth.Z"]
        hit = (a < 1e8) & (b < 1e8)
        out["depth_coverage_mismatch"] = float(np.mean((a < 1e8) != (b < 1e8)))
        if hit.any():
            rel = np.abs(a[hit] - b[hit]) / b[hit]
            out["depth_relative_median"], out["depth_relative_p99"] = float(np.median(rel)), float(
                np.percentile(rel, 99))
    for name, comps in (("normal", "XYZ"), ("albedo", "RGB")):
        if all(f"{name}.{c}" in test and f"{name}.{c}" in ref for c in comps):
            d = np.abs(np.stack([test[f"{name}.{c}"] - ref[f"{name}.{c}"] for c in comps], -1)).max(-1)
            out[name + "_abs_median"], out[name + "_abs_p99"] = float(np.median(d)), float(np.percentile(d, 99))
    return out


def compare_images(doc, camera, ref_path, test_path, out):
    ref_ch, test_ch = io.read(ref_path), io.read(test_path)
    ref, test = io.rgb(ref_ch), io.rgb(test_ch)
    if ref.shape != test.shape:
        raise SystemExit(f"size mismatch {ref.shape} vs {test.shape}")
    if not np.isfinite(test).all():
        raise SystemExit("test image contains NaN or infinity")
    exposure = exposure_of(doc, camera)
    h, w = ref.shape[:2]
    fmap = M.flip_map(test, ref, exposure)

    def stats(mask=None):
        ratio, chroma = M.color_ratio(test, ref, mask)
        sel = mask if mask is not None else np.ones((h, w), bool)
        return {"rel_mse": M.rel_mse(test, ref, exposure, mask),
                "rel_mse_trimmed_0.1pct": M.rel_mse(test, ref, exposure, mask, 0.001),
                "luminance_bias": M.luminance_bias(test, ref, mask), "flip_mean": float(fmap[sel].mean()),
                "color_ratio": ratio, "chroma_ratio": chroma,
                "mean_nits_test": float(M.luminance(test)[sel].mean()),
                "mean_nits_ref": float(M.luminance(ref)[sel].mean()), "pixels": int(sel.sum())}

    report = {"scene": doc["name"], "camera": camera, "reference": ref_path, "test": test_path,
              "resolution": [w, h], "exposure_multiplier": exposure, "whole": stats(),
              "regions": {n: stats(m) for n, m in regions_for(doc, camera, h, w).items()},
              "geometry": geometry_agreement(test_ch, ref_ch)}
    os.makedirs(out, exist_ok=True)
    a, b = M.tonemap(ref, exposure), M.tonemap(test, exposure)
    ya, yb = M.luminance(ref) * exposure, M.luminance(test) * exposure
    signed = (yb - ya) / (ya + np.sqrt(M.EPS))
    io.write_png(os.path.join(out, "side_by_side.png"),
                 draw.grid([draw.labelled(a, "reference"), draw.labelled(b, "test"),
                            draw.labelled(draw.diverging(signed / 0.5), "luminance +/-50%"),
                            draw.labelled(draw.heat(fmap), "flip %.4f" % fmap.mean())], 2))
    io.write_png(os.path.join(out, "difference_luminance.png"), draw.diverging(signed / 0.5))
    io.write_png(os.path.join(out, "difference_flip.png"), draw.heat(fmap))
    with open(os.path.join(out, "report.json"), "w") as f:
        json.dump(report, f, indent=1)
    return report


def compare_sequence(doc, camera, frame_paths, ref_path, out, tolerance):
    """Temporal variance over all frames; against a converged reference (default: mean of the last 10 %),
    frames until whole-image relMSE stays within tolerance; per-region step response."""
    exposure = exposure_of(doc, camera)
    frames = np.stack([io.read_rgb(p) for p in frame_paths])
    n, h, w = frames.shape[:3]
    tail = frames[-max(1, n // 10):].mean(axis=0)
    ref = io.read_rgb(ref_path) if ref_path else tail
    errors = [M.rel_mse(f, ref, exposure) for f in frames]
    report = {"scene": doc["name"], "camera": camera, "frames": n,
              "converged_reference": ref_path or "mean of last 10 % of frames", "tolerance_rel_mse": tolerance,
              "convergence_frames": M.convergence_frames(errors, tolerance), "rel_mse_per_frame": errors,
              "temporal": M.temporal_variance(frames, exposure), "regions": {}}
    for name, mask in regions_for(doc, camera, h, w).items():
        values = [float(M.luminance(f)[mask].mean()) for f in frames]
        final = float(M.luminance(ref)[mask].mean())
        report["regions"][name] = {
            "temporal": M.temporal_variance(frames, exposure, mask),
            "frames_to_50pct": M.step_response(values, values[0], final, 0.5),
            "frames_to_90pct": M.step_response(values, values[0], final, 0.9)}
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "sequence.json"), "w") as f:
        json.dump(report, f, indent=1)
    return report


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["image", "sequence"])
    ap.add_argument("--scene", required=True)
    ap.add_argument("--camera")
    ap.add_argument("--ref")
    ap.add_argument("--test")
    ap.add_argument("--frames", help="glob of frame EXRs, sorted by name")
    ap.add_argument("--tolerance", type=float, default=0.01)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    doc = json.load(open(a.scene))
    camera = a.camera or doc["cameras"][0]["name"]
    if a.mode == "image":
        r = compare_images(doc, camera, a.ref, a.test, a.out)
        print(json.dumps({"whole": r["whole"], "geometry": r["geometry"]}, indent=1))
        for n, s in r["regions"].items():
            print(f"{n:24s} relMSE {s['rel_mse']:.5f}  bias {s['luminance_bias']}  FLIP {s['flip_mean']:.4f}")
    else:
        paths = sorted(glob.glob(a.frames))
        if len(paths) < 2:
            raise SystemExit("need at least two frames")
        r = compare_sequence(doc, camera, paths, a.ref, a.out, a.tolerance)
        print(json.dumps({k: r[k] for k in ("frames", "convergence_frames", "temporal")}, indent=1))


if __name__ == "__main__":
    main()
