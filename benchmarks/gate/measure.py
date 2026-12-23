"""Numbers from what the engine, the lab and the path tracer wrote. Pure functions: the self-check runs them on made-up input."""
import math
import os
import re
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "compare"))
import imageio as io  # noqa: E402
import metrics as M  # noqa: E402

MISS = 1e8  # the path tracer writes 1e10 where nothing was hit; the engine writes 0

# ------------------------------------------------------------------ images


def engine_buffers(paths):
    """{buffer: EXR path} of a capture -> {buffer: array}; colours (h, w, 3), others (h, w)."""
    out = {}
    for name, path in paths.items():
        ch = io.read(path)
        out[name] = io.rgb(ch) if "R" in ch else next(iter(ch.values())).astype(np.float64)
    return out


def truth_buffers(path):
    """The path tracer's EXR -> total, indirect (all light that is neither seen directly nor direct from a light entity),
    analytic (that direct light), emission, depth, error."""
    ch = io.read(path)
    total = io.rgb(ch)
    layer = lambda n: io.rgb(ch, n + ".")
    emission, analytic = layer("emission"), layer("analytic_diffuse") + layer("analytic_specular")
    return {"total": total, "emission": emission, "analytic": analytic, "indirect": total - emission - analytic,
            "depth": ch["depth.Z"].astype(np.float64), "albedo": layer("albedo"), "error": ch["error.Y"].astype(np.float64)}


def surfaces(engine, truth):
    return (engine["depth"] > 0) & (truth["depth"] < MISS)


def bias(test, ref, mask):
    a, b = M.luminance(test)[mask].mean(), M.luminance(ref)[mask].mean()
    return None if not b > 0 else float(a / b - 1)


def indirect(engine, truth, regions):
    """Mean indirect luminance of the engine against the path tracer, over all surfaces and by region."""
    mask = surfaces(engine, truth)
    out = {"bias": bias(engine["indirect"], truth["indirect"], mask),
           "engine_nits": float(M.luminance(engine["indirect"])[mask].mean()),
           "truth_nits": float(M.luminance(truth["indirect"])[mask].mean()), "regions": {}}
    if "metallic" in engine:  # information: the engine has no reflections yet
        out["bias_without_metals"] = bias(engine["indirect"], truth["indirect"], mask & (engine["metallic"] < 0.5))
    h, w = mask.shape
    for r in regions:
        m = M.polygon_mask(r["polygon"], h, w) & mask
        if m.any():
            out["regions"][r["name"]] = {"indirect_bias": bias(engine["indirect"], truth["indirect"], m),
                                         "total_bias": bias(engine["hdr"], truth["total"], m), "pixels": int(m.sum())}
    return out


def region_errors(engine, truth, regions):
    """relMSE of the HDR picture. Its floor is set by the path tracer's own mean, so no exposure enters."""
    scale = 1 / max(float(M.luminance(truth["total"])[truth["depth"] < MISS].mean()), 1e-9)
    h, w = truth["depth"].shape
    return {r["name"]: {"rel_mse": M.rel_mse(engine["hdr"], truth["total"], scale, M.polygon_mask(r["polygon"], h, w))}
            for r in regions}


def agreement(engine, truth):
    """Is it the same geometry, material and direct light? Numbers that show what an import lost."""
    mask = surfaces(engine, truth)
    out = {"coverage_mismatch": float(np.mean((engine["depth"] > 0) != (truth["depth"] < MISS)))}
    out["depth_relative_p99"] = float(np.percentile(np.abs(engine["depth"][mask] / truth["depth"][mask] - 1), 99))
    if "albedo" in engine:
        out["albedo_abs_p99"] = float(np.percentile(np.abs(engine["albedo"] - truth["albedo"]).max(-1)[mask], 99))
    for name, a, b in (("direct_light_bias", "direct", "analytic"), ("emissive_bias", "emissive", "emission")):
        if a in engine:
            out[name] = bias(engine[a], truth[b], mask)
    outside = (engine["depth"] <= 0) & (truth["depth"] >= MISS)
    if outside.any():  # what is seen of the sky itself
        out["sky_bias"] = bias(engine["hdr"], truth["total"], outside)
    return out


def noise(truth, regions):
    """Standard error of the path tracer's region means relative to their indirect light, from its per-pixel estimate
    (independent pixels)."""
    mask = truth["depth"] < MISS
    y = M.luminance(truth["indirect"])

    def relative(m):
        mean = y[m].mean()
        return float(math.sqrt(np.sum(truth["error"][m] ** 2)) / m.sum() / mean) if mean > 0 else float("inf")

    h, w = mask.shape
    by_region = {r["name"]: relative(M.polygon_mask(r["polygon"], h, w) & mask) for r in regions}
    total = M.luminance(truth["total"])[mask]
    return {"whole": relative(mask), "regions": by_region,
            "median_pixel_relative": float(np.median(truth["error"][mask] / np.maximum(total, 1e-9)))}


# A fifth of the 10 % limit for any region, and far less for the mean over the image.
NOISE_WHOLE, NOISE_REGION = 0.005, 0.02


def converged(n):
    return n["whole"] <= NOISE_WHOLE and all(v <= NOISE_REGION for v in n["regions"].values())


def outdoor_nits(doc, sky_nits):
    """Luminance of level ground outside, in the sun and under the uniform sky."""
    sun = next(l for l in doc["lights"] if l["type"] == "sun")
    ground = float(np.dot(doc["materials"]["ground"]["base_color"], M.LUMA))
    y = sun["direction_to_sun"][1]
    return ground * (sun["illuminance_lux"] * max(y, 0) / math.pi + float(np.dot(sky_nits, M.LUMA)))


def leak(engine, outdoor, block=16):
    """Light in the sealed room: mean and brightest block, as shares of outdoor luminance. None for all if the capture
    shows no room, since a black picture of nothing must not pass."""
    hit = engine["depth"] > 0
    empty = {"share": None, "mean_share": None, "surface_share": float(hit.mean())}
    if hit.mean() < 0.99 or not (engine["albedo"][hit].mean() > 0.05) or not np.isfinite(engine["hdr"]).all():
        return empty
    y = M.luminance(engine["hdr"])
    h, w = y.shape[0] // block * block, y.shape[1] // block * block
    blocks = y[:h, :w].reshape(h // block, block, w // block, block).mean(axis=(1, 3))
    worst = float(blocks.max())
    return {"share": worst / outdoor, "mean_share": float(y[hit].mean() / outdoor),
            "worst_block_nits": worst, "surface_share": float(hit.mean())}


# ------------------------------------------------------------------ timers and logs


STEADY = 0.05  # this GPU is at times 20 to 25 % slower for seconds; a run whose windows differ by more does not count


def _gi(record):
    return float(sum(v for k, v in record["gpu"]["passes_ms"].items() if k.startswith("gi.")))


BUSY, TRAFFIC_LIMIT, TRAFFIC_SHARE = 0.3, 8000, 0.05  # as tools/memwatch.cpp judges


def judge_traffic(rows, start, end):
    """The watch's own rule on the part of its log that was timed: rows are (unix_time, gpu_used, cpu_mb_s), each for
    the quarter second before its time. Loading the model before the timed captures moves much memory itself."""
    cpu = [c for t, used, c in rows if start + 0.25 <= t <= end and used >= BUSY]
    if not cpu:
        return "no verdict", 0, 0.0
    share = sum(c > TRAFFIC_LIMIT for c in cpu) / len(cpu)
    return ("disturbed" if share > TRAFFIC_SHARE else "quiet"), len(cpu), share


def timing_run(run):
    """One engine session: {"short": record, "long": [records], "windows": [records]}. A window is a capture whose timed
    frames take about half a second; its GI time is the sum of its per-pass medians."""
    windows = [_gi(c) for c in run["windows"]]
    short = run.get("short")
    walls = [(c["total_ms"] - short["total_ms"]) / (c["frames"] - short["frames"])
             for c in run.get("long", []) if short and c["frames"] > short["frames"]]
    spread = lambda v: float(max(v) / min(v) - 1) if len(v) > 1 and min(v) > 0 else None
    out = {"windows_ms": windows, "walls_ms": walls, "window_spread": spread(windows), "wall_spread": spread(walls),
           "frames": sum(c["gpu"]["frames_measured"] for c in run["windows"])}
    # The rule is about the half-second medians. Walls come from whole calls, processor work included: the larger of
    # the two is used, which can only raise the bound.
    out["disturbed"] = bool(run.get("disturbed"))
    out["ended"] = run.get("ended")
    out["traffic"] = run.get("traffic", ["not checked", ""])
    out["steady"] = not out["disturbed"] and out["window_spread"] is not None and out["window_spread"] <= STEADY
    return out


def gi_time(runs, needed=300):
    """runs: the sessions in the order they ran. The first steady one counts, not the fastest; all are listed. The wall
    clock of a frame is the difference of two calls' times over that of their frames (validation.md); what of it no timer
    explains is added to the GI time as its upper bound."""
    listed = [timing_run(r) for r in runs]
    kept = next((i for i, r in enumerate(listed) if r["steady"]), None)
    out = {"ms": None, "frames": 0, "runs": listed, "kept": kept, "dropped": len(listed) - (kept is not None)}
    if kept is None:
        return out
    run, numbers = runs[kept], listed[kept]
    passes = {}
    for c in run["windows"]:
        for k, v in c["gpu"]["passes_ms"].items():
            passes.setdefault(k, []).append(v)
    out.update(frames=numbers["frames"], passes_ms={k: float(np.median(v)) for k, v in passes.items()},
               frame_ms=float(np.median([c["gpu"]["frame_ms"] for c in run["windows"]])),
               wall_ms=float(max(numbers["walls_ms"])) if numbers["walls_ms"] else None)
    out["all_passes_ms"] = float(sum(out["passes_ms"].values()))
    if numbers["frames"] >= needed and any(k.startswith("gi.") for k in passes):
        out["ms"] = float(np.median(numbers["windows_ms"]))
        if out["wall_ms"] is not None:
            out["bound_ms"] = out["ms"] + max(0.0, out["wall_ms"] - out["all_passes_ms"])
    return out


RAYS_PER_PROBE = 64  # kRays in engine/radiance/realtime/src/gpu_types.h


def lab_ray_rate(text):
    """Screen probes' rays, which look up the cache where they hit, over the time of the pass that traces them."""
    probes = re.search(r"^probes (\d+) \(adaptive", text, re.M)
    trace = re.search(r"^\s*gi\.trace\s+median\s+([\d.]+)", text, re.M)
    total = re.search(r"^\s*all gi\.\*\s+median\s+([\d.]+)", text, re.M)
    if not probes or not trace or not float(trace[1]) > 0:
        return {"mrays": None}
    rays = int(probes[1]) * RAYS_PER_PROBE
    return {"mrays": rays / float(trace[1]) / 1000, "probes": int(probes[1]), "rays": rays, "trace_ms": float(trace[1]),
            "lab_all_gi_ms": float(total[1]) if total else None}


def lab_switch(text, smallest_share=0.02):
    m = re.search(r"switched in frame (\d+): (\d+)% of the image changes, there from ([\d.eE+-]+) to ([\d.eE+-]+) nits; "
                  r"half of the change after (-?\d+) frames, 90% after (-?\d+), 98% after (-?\d+)", text)
    if not m:
        return {"frames": None}
    out = {"changed_share": int(m[2]) / 100, "nits_before": float(m[3]), "nits_after": float(m[4]),
           "frames_50": int(m[5]), "frames_98": int(m[7]), "frames": int(m[6])}
    if out["changed_share"] < smallest_share:  # too little of the picture changes to measure anything
        out["frames"] = None
    return out


def flicker(paths, needed=120):
    """Temporal standard deviation of a static camera's frames as shown, in display levels of 255."""
    if len(paths) < needed:
        return {"mean_levels": None, "frames": len(paths)}
    stack = np.stack([io.read_png(p) @ M.LUMA for p in paths[-needed:]]) * 255
    std = stack.std(axis=0, ddof=1)
    return {"mean_levels": float(std.mean()), "p99_levels": float(np.percentile(std, 99)), "frames": needed}
