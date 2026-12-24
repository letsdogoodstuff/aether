#!/usr/bin/env python3
"""The numbers and sheets of the comparison, from whatever exists: Unreal's renders, Aether's pictures, the path tracer's
images. --check: only the scene check and the calibration (exit 1 if they fail). Needs numpy and OpenImageIO (Blender's
Python)."""
import argparse
import glob
import math
import os
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, HERE)
import halves as H  # noqa: E402
import common as C  # noqa: E402

M = T = io = draw = live = None


def load(gate_dir):
    global M, T, io, draw, live
    sys.path.insert(1, gate_dir)
    sys.path.insert(2, os.path.join(os.path.dirname(gate_dir), "compare"))
    import draw as draw_
    import imageio as io_
    import live as live_
    import measure as measure_
    import metrics as metrics_
    M, T, io, draw, live = metrics_, measure_, io_, draw_, live_


# ---------------------------------------------------------------- reading

class Side:
    def __init__(self, work, aether_dir, truth_dir):
        self.work, self.truth_dir = work, truth_dir
        read = lambda p, otherwise: C.read_json(p) if os.path.exists(p) else otherwise
        self.state = read(os.path.join(work, "state.json"), {"done": {}, "failed": {}, "facts": {}})
        self.jobs = {}
        self.levels = {}
        for name in ("check", "render"):
            job = read(os.path.join(work, f"job_{name}.json"), {"order": [], "levels": []})
            self.levels.update({l["name"]: l for l in job["levels"]})
            for step in job["order"]:
                if step["kind"] in ("render", "geometry"):
                    self.jobs[step["key"]] = step
        self.aether = read(os.path.join(aether_dir, "manifest.json"), {"views": {}})
        self.gain = None

    def renders(self, **wanted):
        for step in self.jobs.values():
            if step["kind"] == "render" and all(step.get(k) == v for k, v in wanted.items()):
                yield step

    def frames(self, render, ext="exr"):
        return sorted(glob.glob(os.path.join(render["out"], "*." + ext)))

    def unreal_nits(self, render):
        """The mean of the render's frames, in nits."""
        files = self.frames(render)
        if not files or render["key"] not in self.state["done"] or not self.gain:
            return None
        total = sum(io.read_rgb(f) for f in files)
        return total / len(files) / self.gain

    def document(self, level):
        return C.read_json(self.levels[level]["doc"])

    def camera(self, level, name):
        return next(c for c in self.document(level)["cameras"] if c["name"] == name)

    def truth(self, level, camera, size):
        """Path tracer image of the view at this size, or None. The sealed room's truth is black."""
        files = sorted(glob.glob(os.path.join(self.truth_dir or "", f"{level}_{camera}_*.exr")), key=os.path.getmtime)
        for f in reversed(files):
            t = T.truth_buffers(f)
            if t["total"].shape[1::-1] == tuple(size):
                second = os.path.join(self.work, "refs", os.path.basename(f)[:-4] + ".half.exr")
                if os.path.exists(second):  # an independent half: its noise can be taken out (halves.py)
                    other = io.read_rgb(second)
                    mine = os.path.join(self.work, "refs", os.path.basename(f))  # a copy that may have more samples
                    if os.path.exists(mine):
                        t["total"] = io.read_rgb(mine)
                    t["halves"] = (t["total"], other)
                    t["total"] = (t["total"] + other) / 2
                return t
        return None


# ---------------------------------------------------------------- the check

CALIBRATION_LIMIT = 0.05
LIMITS = {"coverage": 0.01, "depth_median": 0.005, "depth_p99": 0.02, "normal_median_deg": 1.0, "albedo_median": 0.01}


def calibration(side):
    """What Unreal's pictures read on a plane with a known answer. The emissive card gives the factor from nits to the
    values in the files; every light is then held against its closed form with that factor."""
    rows, ratios = [], {}
    for render in side.jobs.values():
        if render["kind"] != "render" or not render["level"].startswith("calib_"):
            continue
        files = side.frames(render)
        if render["key"] not in side.state["done"] or not files:
            rows.append({"scene": render["level"], "expected": side.document(render["level"])["expected_nits"], "measured": None, "ratio": None})
            continue
        image = sum(io.read_rgb(f) for f in files) / len(files)
        h, w = image.shape[:2]
        centre = float(M.luminance(image[h // 2 - 8:h // 2 + 8, w // 2 - 8:w // 2 + 8]).mean())
        expected = side.document(render["level"])["expected_nits"]
        ratios[render["level"]] = centre / expected
        rows.append({"scene": render["level"], "expected": expected, "measured": centre})
    gain = ratios.get("calib_emissive")
    for row in rows:
        row["ratio"] = None if not gain or row["measured"] is None else row["measured"] / row["expected"] / gain
    side.gain = gain
    ok = bool(gain) and len(rows) == 6 and all(r["ratio"] is not None and abs(r["ratio"] - 1) <= CALIBRATION_LIMIT for r in rows)
    return {"gain": gain, "rows": rows, "ok": ok}


def inverse_mapping(mapping, v):
    out = [None] * 3
    for i, (axis, sign) in enumerate(C.MAPPINGS[mapping]):
        out[axis] = sign * v[..., i]
    return np.stack(out, axis=-1)


def geometry_numbers(unreal, ours, mapping):
    """unreal: {"depth" (h,w,3; cm), "normal" (Unreal axes), "albedo"}; ours: depth in metres (0 or >1e8: nothing),
    albedo, and normal if there is one."""
    depth = unreal["depth"][..., 0].astype(np.float64) / 100
    hit_u = (depth > 0) & (depth < 1000)  # the sky dome is 2 km away
    hit_o = (ours["depth"] > 0) & (ours["depth"] < T.MISS)
    both = hit_u & hit_o
    out = {"coverage": float(np.mean(hit_u != hit_o))}
    error = np.abs(depth[both] / ours["depth"][both] - 1)
    out.update(depth_median=float(np.median(error)), depth_p99=float(np.percentile(error, 99)))
    if ours.get("normal") is not None:
        n = inverse_mapping(mapping, unreal["normal"].astype(np.float64))
        cos = np.clip((n * ours["normal"]).sum(-1) / np.maximum(np.linalg.norm(n, axis=-1) * np.linalg.norm(ours["normal"], axis=-1), 1e-9), -1, 1)
        angle = np.degrees(np.arccos(cos[both]))
        out.update(normal_median_deg=float(np.median(angle)), normal_p99_deg=float(np.percentile(angle, 99)))
    diff = np.abs(unreal["albedo"].astype(np.float64) - ours["albedo"]).max(-1)[both]
    out.update(albedo_median=float(np.median(diff)), albedo_p99=float(np.percentile(diff, 99)))
    out["ok"] = all(out.get(k, 0) <= v for k, v in LIMITS.items())
    return out


def our_geometry(side, level, camera, size):
    view = side.aether.get("views", {}).get(f"{level}-{camera}")
    if view and "flat720" in view:
        buffers = T.engine_buffers({k: v for k, v in view["flat720"].items() if k in ("depth", "normal", "albedo") and os.path.exists(v)})
        return dict(buffers), "Aether's buffers"
    files = sorted(glob.glob(os.path.join(side.truth_dir or "", f"{level}_{camera}_*.exr")))
    if files:
        ch = io.read(files[-1])
        if ch["depth.Z"].shape[::-1] == tuple(size):
            out = {"depth": ch["depth.Z"].astype(np.float64), "albedo": io.rgb(ch, "albedo.")}
            out["normal"] = np.stack([ch["normal." + c] for c in "XYZ"], -1).astype(np.float64) if "normal.X" in ch else None
            return out, "the path tracer's buffers"
    return None, None


def check(side):
    out = {"calibration": calibration(side), "views": {}}
    for step in side.jobs.values():
        if step["kind"] != "geometry":
            continue
        name = f"{step['level']}-{step['camera']}"
        w, h = step["size"]
        if step["key"] not in side.state["done"]:
            out["views"][name] = {"ok": False, "why": "Unreal gave no buffers"}
            continue
        unreal = {b: np.fromfile(f"{step['out']}.{b}.f32", np.float32).reshape(h, w, 3) for b in ("depth", "normal", "albedo")}
        ours, source = our_geometry(side, step["level"], step["camera"], step["size"])
        if ours is None:
            out["views"][name] = {"ok": None, "why": "nothing of ours to compare with (run aether.py, or give --truth-dir)"}
            continue
        numbers = geometry_numbers(unreal, ours, side.state["facts"][step["level"] + " built"]["mapping"])
        out["views"][name] = dict(numbers, against=source)
    seen = [v["ok"] for v in out["views"].values()]
    out["ok"] = out["calibration"]["ok"] and any(seen) and False not in seen
    return out


def check_text(result):
    cal = result["calibration"]
    lines = ["# Scene check: " + ("PASSED" if result["ok"] else "DID NOT PASS"), "",
             f"Factor from nits to the values in Unreal's files (emissive card): {cal['gain']}", "",
             "| plane under | expected nits | read / factor | ratio |", "|---|---|---|---|"]
    for r in cal["rows"]:
        measured = None if r["measured"] is None or not cal["gain"] else r["measured"] / cal["gain"]
        lines.append(f"| {r['scene'][6:]} | {r['expected']:.4g} | {'-' if measured is None else f'{measured:.4g}'} | "
                     f"{'-' if r['ratio'] is None else f'{r[chr(114) + chr(97) + chr(116) + chr(105) + chr(111)]:.3f}'} |")
    lines += ["", f"Limit: within {CALIBRATION_LIMIT:.0%}.", "", "Geometry and material (limits " + str(LIMITS) + "):", ""]
    lines += [f"- {name}: {v}" for name, v in result["views"].items()]
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------- still pictures (row 4)

def regions_of(document, camera):
    return [r for r in document.get("regions", []) if r.get("camera") == camera] or \
        [{"name": "whole picture", "polygon": [[0, 0], [1, 0], [1, 1], [0, 1]]}]


def errors(image, truth, regions):
    scale = 1 / max(float(M.luminance(truth["total"])[truth["depth"] < T.MISS].mean()), 1e-9)
    h, w = truth["depth"].shape
    mask = truth["depth"] < T.MISS
    out = {"rel_mse": {}, "uncertainty": {}, "bias": T.bias(image, truth["total"], mask)}
    for r in regions:
        inside = M.polygon_mask(r["polygon"], h, w)
        if "halves" in truth:
            got = H.region(image, *truth["halves"], scale, inside)
            out["rel_mse"][r["name"]], out["uncertainty"][r["name"]] = got["value"], (got["blocks"], got["noise"])
        else:
            out["rel_mse"][r["name"]] = M.rel_mse(image, truth["total"], scale, inside)
    return out


def stills(side, report_dir):
    rows, sheets = {}, []
    for render in sorted(side.renders(style="flat"), key=lambda r: r["id"]):
        if render["level"].startswith("calib_") or render["frames"] != C.AVERAGED or render["size"] != [1280, 720] or render["tracing"] != "hw":
            continue
        level, camera = render["level"], render["camera"]
        name = f"{level}-{camera}"
        cam = side.camera(level, camera)
        truth = side.truth(level, camera, (1280, 720))
        pictures = {}
        ours = side.aether.get("views", {}).get(name)
        if ours and "flat720" in ours:
            pictures["AETHER"] = io.read_rgb(ours["flat720"]["hdr"])
        for tracing in C.TRACING:
            other = next(side.renders(level=level, camera=camera, style="flat", tracing=tracing, size=[1280, 720], frames=C.AVERAGED), None)
            image = other and side.unreal_nits(other)
            if image is not None:
                pictures["UNREAL " + tracing.upper()] = image
        if not pictures:
            continue
        entry = {"ev100": cam.get("ev100")}
        if "UNREAL HW" in pictures and "UNREAL SW" in pictures:
            a, b = M.luminance(pictures["UNREAL HW"]), M.luminance(pictures["UNREAL SW"])
            entry["hw_sw_mean_difference"] = float(np.abs(a - b).mean() / max(b.mean(), 1e-9))
        sealed = "sealed" in level
        if side.document(level).get("sky", {}).get("type") == "atmosphere":
            truth = None  # both engines show the air, which the path tracer does not know
            entry["in_air"] = True
        if truth and not sealed:
            entry["against_path_tracer"] = {k: errors(v, truth, regions_of(side.document(level), camera)) for k, v in pictures.items()}
        entry["mean_nits"] = {k: float(M.luminance(v).mean()) for k, v in pictures.items()}
        rows[name] = entry
        if cam.get("ev100") is None:  # the file gives none: one exposure from the pictures' mean
            exposure = 0.3 / max(float(np.mean([M.luminance(v).mean() for v in pictures.values()])), 1e-9)
        else:
            exposure = 1 / (1.2 * 2 ** cam["ev100"]) * (64 if sealed else 1)
        top = [draw.labelled(M.tonemap(v, exposure), f"{k} {name}") for k, v in pictures.items()]
        reference = truth["total"] if truth else None
        if reference is not None:
            top.append(draw.labelled(M.tonemap(reference, exposure), "PATH TRACER"))
            floor = max(0.1 * float(M.luminance(reference).mean()), 1e-9)
            difference = lambda v: draw.diverging(np.clip((M.luminance(v) - M.luminance(reference)) / np.maximum(M.luminance(reference), floor) / 0.5, -1, 1))
            below = [draw.labelled(difference(v), f"{k} - PATH TRACER +-50%") for k, v in pictures.items()] + [np.zeros_like(top[0])]
        columns = len(top)
        small = [draw.downscale(i, 2) if False else i for i in top + (below if reference is not None else [])]
        path = os.path.join(report_dir, f"{name}.png")
        io.write_png(path, draw.grid(small, columns))
        sheets.append(path)
    return rows, sheets


def defaults_sheets(side, report_dir):
    sheets = []
    for render in sorted(side.renders(style="default", tracing="hw", size=[1920, 1080]), key=lambda r: r["id"]):
        if render["frames"] != 1:
            continue
        files = side.frames(render, "png")
        name = f"{render['scene']}-{render['camera']}"
        ours = side.aether.get("views", {}).get(name)
        if not files or not ours:
            continue
        clear = render["setup"] == "same_light" and "same_light" in ours  # Unreal's level with the same sun has no fog and no clouds
        picture = ours["same_light" if clear else "look"]
        a = io.read_rgb(picture) if picture.endswith(".exr") else np.stack([io.read(picture)[c] for c in "RGB"], -1)
        u = np.stack([io.read(files[-1])[c] for c in "RGB"], -1)
        path = os.path.join(report_dir, f"{name}_default_{render['setup']}.png")
        io.write_png(path, draw.grid([draw.labelled(a, "AETHER, NO FOG OR CLOUDS" if clear else "AETHER AS SHIPPED"), draw.labelled(u, "UNREAL " + {"same_light": "BASIC LEVEL, SAME SUN, NO FOG OR CLOUDS", "untouched": "BASIC LEVEL, UNTOUCHED", "new_project": "NEW PROJECT"}[render["setup"]])], 2))
        sheets.append(path)
    return sheets


def row4(rows):
    out = {}
    for tracing in ("HW", "SW"):
        ours, theirs = [], []
        for name, entry in rows.items():
            e = entry.get("against_path_tracer", {})
            if "AETHER" in e and "UNREAL " + tracing in e:
                for region, value in e["AETHER"]["rel_mse"].items():
                    ours.append(value)
                    theirs.append(e["UNREAL " + tracing]["rel_mse"][region])
        if ours:
            ratio = float(np.mean(ours) / max(np.mean(theirs), 1e-12))
            each = [max(a, 0) / max(b, 1e-12) for a, b in zip(ours, theirs)]  # a noise-free value may come out below 0
            out[tracing] = {"aether_rel_mse": float(np.mean(ours)), "lumen_rel_mse": float(np.mean(theirs)), "ratio": ratio, "regions": len(ours),
                            "median_region_ratio": float(np.median(each)), "regions_no_worse": sum(r <= 1 for r in each),
                            "verdict": "pass" if ratio <= 1 else "rethink" if ratio > 2 else "between"}
    return out


# ---------------------------------------------------------------- motion (row 7, switch)

def flicker_of(stack):
    """stack: (frames, h, w) linear luminance."""
    mean, std = stack.mean(0), stack.std(0, ddof=1)
    level = max(float(mean.mean()), 1e-9)
    return {"mean": float(std.mean() / level), "p99": float(np.percentile(std, 99) / level), "frames": len(stack)}


def motion(side, more=()):
    """more: further recordings of ours as (name, {"stem", "settle"}), to stand in the same table."""
    out = {"flicker": {}, "switch": {}}
    after_lamp = {}  # (frames, blocks high, wide) in nits, cut off at our white; index 0: the last picture before
    for tracing in C.TRACING:
        for kind in ("flicker", "switch"):
            render = next((r for r in side.jobs.values() if r["kind"] == "render" and r["id"].startswith("stage3-main-" + kind) and r["tracing"] == tracing), None)
            if not render or render["key"] not in side.state["done"] or not side.gain:
                continue
            files = side.frames(render)
            frames = (M.luminance(io.read_rgb(f)) / side.gain for f in files)
            if kind == "switch":  # Unreal's files hold all the light, our recording stops at white: cut theirs there too
                white = live.nits(live.SWITCH_EV100)
                after_lamp["Lumen " + tracing] = np.stack([M_blocks(M.luminance(np.clip(io.read_rgb(f) / side.gain, 0, white)))
                                                           for f in files[render["switch_at"] - 1:]])
                continue
            if kind == "flicker":
                out["flicker"]["Lumen " + tracing] = flicker_of(np.stack([f.astype(np.float32) for f in frames]))

    f = side.aether.get("flicker")
    if f and os.path.exists(f["stem"] + ".json"):
        info = live.read(f["stem"])
        out["flicker"]["Aether"] = flicker_of(np.stack([p.astype(np.float32) / 65535 * live.nits(f["ev100"]) for p in info["pictures"].values()]))
    for name, s in [("Aether", side.aether.get("switch")), *more]:
        if s and os.path.exists(s["stem"] + ".json"):
            means = live.read(s["stem"])["block_means"]  # parts of white, not nits
            after_lamp[name] = np.stack([means[i] for i in sorted(means) if i >= s["settle"] - 1]) * live.nits(live.SWITCH_EV100)
    out["switch"] = switch_together(after_lamp)
    for tracing in ("Lumen hw", "Lumen sw"):
        if "Aether" in out["flicker"] and tracing in out["flicker"]:
            ratio = out["flicker"]["Aether"]["mean"] / max(out["flicker"][tracing]["mean"], 1e-9)
            out["flicker"]["ratio to " + tracing] = {"ratio": ratio, "verdict": "pass" if ratio <= 1 else "between"}
    return out


def M_blocks(a, size=16):
    h, w = a.shape[0] // size * size, a.shape[1] // size * size
    return a[:h, :w].reshape(h // size, size, w // size, size).mean(axis=(1, 3))


def switch_together(sequences, changed_by=0.2):
    """Frames from the lamp's change until what is left stays under 10 %, for all on the same blocks: those that changed
    by more than `changed_by` nits in every sequence. "frames": sum over the blocks of |block - goal| (noise included;
    the gate's figure). "frames_mean_light": the sum with signs, the mean light still too much. The goal is the mean of
    the last 8 pictures, so a remainder that outlasts the recording is not seen (None: still above 0.1 there)."""
    if not sequences:
        return {}
    goals = {n: a[-8:].mean(0) for n, a in sequences.items()}
    common = np.all([np.abs(a[0] - goals[n]) > changed_by for n, a in sequences.items()], axis=0)
    out = {}
    for name, a in sequences.items():
        goal, start = goals[name], a[0] - goals[name]
        def frames(left):
            above = [t for t in range(1, len(a)) if abs(left[t]) > 0.1]
            last = above[-1] if above else 0
            return last + 1 if last < len(a) - 8 else None
        out[name] = {"frames": frames([np.abs(f - goal)[common].sum() / np.abs(start[common]).sum() for f in a]),
                     "frames_mean_light": frames([(f - goal)[common].sum() / start[common].sum() for f in a]),
                     "blocks_share": float(common.mean()), "recorded": len(a) - 1}
    return out


def video(side, report_dir, film):
    """Unreal on the left, ours on the right, the village's path by day. film: Aether's recording (mp4), with the record
    of how it was made beside it (<name>_live.json). Unreal's frames come from Movie Render Queue."""
    render = next((r for r in side.jobs.values() if r["kind"] == "render" and r.get("path") and r["tracing"] == "hw"), None)
    record = film and os.path.splitext(film)[0] + "_live.json"
    if not render or not film or not os.path.exists(film) or not os.path.exists(record) or render["key"] not in side.state["done"]:
        return None
    frames = side.frames(render, "png")
    if len(frames) < render["frames"]:
        return None
    r = C.read_json(record)
    size = lambda v: f"{v[0]}x{v[1]}"
    live = r.get("live") or r.get("measured")  # the same path in real time
    ours = [f"AETHER RADIANCE MODE, " + ("FILMED IN REAL TIME" if r["realtime"] else f"RENDERED OFFLINE, {r.get('samples', 16)} SAMPLES A PICTURE"),
            f"INTERNAL {size(r['internal_size'])}, OUTPUT {size(r.get('output_size', r['internal_size']))}",
            f"SAME PATH IN REAL TIME: {live['fps']:.0f} PICTURES PER SECOND (60 ASKED), {live['missed']} LATE" if live else "REAL TIME: NOT MEASURED"]
    # its screen percentage is set to 100 in every run
    theirs = ["UNREAL LUMEN HW RT, RENDERED OFFLINE", f"INTERNAL {size(render['size'])}, OUTPUT {size(render['size'])}", "REAL TIME OF THIS PATH: NOT MEASURED"]
    if r.get("rehearsal"):
        ours[0] = "REHEARSAL. " + ours[0]

    def strip(lines):
        image = np.zeros((64, 960, 3))
        for i, line in enumerate(lines):
            image = draw.text(image, line, 6, 5 + 20 * i)
        return image
    labels = os.path.join(report_dir, "video_labels.png")
    io.write_png(labels, np.concatenate([strip(theirs), strip(ours)], axis=1))
    path = os.path.join(report_dir, "village_side_by_side.mp4")
    seconds = min(render["frames"] / render["fps"], r["seconds"], 20)
    first = int(os.path.basename(frames[0]).split(".")[-2])
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error",
                    "-framerate", str(render["fps"]), "-start_number", str(first), "-i", os.path.join(render["out"], "frame.%04d.png"),
                    "-i", film, "-loop", "1", "-i", labels, "-filter_complex",
                    "[0:v]scale=960:540,setsar=1[u];[1:v]fps=30,scale=960:540,setsar=1[a];[u][a]hstack[pictures];"
                    "[2:v]fps=30,setsar=1[top];[top][pictures]vstack,format=yuv420p[out]",
                    "-map", "[out]", "-r", "30", "-t", f"{seconds:.3f}", "-c:v", "libx264", "-crf", "20", path], check=True, timeout=600)
    return path


# ---------------------------------------------------------------- report

def speed_of(record, kept=600):
    """Median of the last `kept` frames, and whether the medians of its stretches of 30 agree within 5 %."""
    frames, gpu = record["frame_ms"][-kept:], record["gpu_ms"]
    stretches = [float(np.median(frames[i:i + 30])) for i in range(0, len(frames) - 29, 30)]
    return {"scale": record["resolution_scale"], "turn_deg_s": record.get("turn", 0), "frames": len(frames), "frame_ms": float(np.median(frames)),
            "p95_ms": float(np.percentile(frames, 95)), "gpu_ms": float(np.median(gpu[-len(gpu) * len(frames) // len(record["frame_ms"]):])) if gpu else None,
            "footprint_mb": round(record["footprint_mb"]), "steady": bool(stretches and max(stretches) / min(stretches) <= 1.05)}


def speed(side):
    out = {"unreal": {}, "aether": {}, "caches_gb": {}}
    perf = os.path.join(side.work, "perf.json")
    if os.path.exists(perf):
        out["unreal"] = C.read_json(perf)
    caches = os.path.join(side.work, "cache_sizes.json")
    if os.path.exists(caches):
        out["caches_gb"] = C.read_json(caches)
    for name, path in side.aether.get("frames", {}).items():
        if os.path.exists(path):
            out["aether"][name] = [speed_of(r) for r in C.read_json(path)]
    return out


def report_text(result):
    lines = ["# Aether against Unreal 5.8 (Lumen)", "", "Scene check: " + ("passed" if result["check"]["ok"] else "**did not pass** (check.md)"), "",
             *([f"Accepted by the lead: {result['accepted']}", ""] if result.get("accepted") else []),
             "## Row 4: error against the path tracer, by region (relMSE)", "", "| Lumen tracing | Aether | Lumen | ratio | verdict | regions |", "|---|---|---|---|---|---|"]
    lines += [f"| {k} | {v['aether_rel_mse']:.4f} | {v['lumen_rel_mse']:.4f} | {v['ratio']:.2f} | {v['verdict']} | {v['regions']} |" for k, v in result["row4"].items()] or ["| - | not measured | | | | |"]
    lines += ["", "Where a second half of the path tracer image exists, the value has the reference's noise taken out: mean of (U - T1)(U - T2) / (((T1 + T2) / 2)^2 + 0.01); 0.01 is the benchmarks' floor in exposed units (a tenth of the mean luminance, squared). +- is one standard deviation from resampling the region's 8x8 blocks (noise and unevenness of the error); noise: the part from the reference's noise alone.",
              "", "The verdict is by the mean over the regions, which one bad region can decide; by region (all must be read):", ""]
    lines += [f"- {k}: median of the region ratios {v['median_region_ratio']:.2f}; no worse than Lumen in {v['regions_no_worse']} of {v['regions']}" for k, v in result["row4"].items()]
    lines += ["", "| view | region | Aether | Lumen HW | Lumen SW |", "|---|---|---|---|---|"]
    for name, entry in result["views"].items():
        e = entry.get("against_path_tracer", {})
        for region in next(iter(e.values()), {"rel_mse": {}})["rel_mse"]:
            cells = []
            for k in ("AETHER", "UNREAL HW", "UNREAL SW"):
                u = e.get(k, {}).get("uncertainty", {}).get(region)
                cells.append("-" if k not in e else f"{e[k]['rel_mse'][region]:.4g}" + (f" +- {u[0]:.2g} (noise {u[1]:.2g})" if u else " (reference noise included)"))
            lines.append(f"| {name} | {region} | " + " | ".join(cells) + " |")
    lines += ["", "## Row 7: static camera flicker (std over 120 frames / mean, linear)", ""]
    lines += [f"- {k}: {v}" for k, v in result["motion"]["flicker"].items()] or ["- not measured"]
    lines += ["", "Aether's is the live picture, which averages for as long as the camera stands; Lumen's frames are Movie Render Queue's with its usual temporal filter. Both are what a still view shows.",
              "", "## Lamp switched off: frames to 90 %", ""]
    lines += ["On equal terms: all cut off at our recording's white, the same blocks for all. The absolute column (noise included) is the gate's figure. This is the old count: the end is each recording's own last 8 frames (60 frames after the switch), so a slow tail is not seen. Lumen has no still with the lamp off, so its end cannot be fixed better; with Lumen only this count can be compared.", "",
              "| | sum of absolute remainders under 10 % from frame | mean light under 10 % from frame |", "|---|---|---|"]
    lines += [f"| {k} | {v['frames']} | {v['frames_mean_light']} |" for k, v in result["motion"]["switch"].items()] or ["| not measured | | |"]
    lines += ["", "## Views (mean nits, bias against the path tracer)", ""]
    for name, entry in result["views"].items():
        lines.append(f"- {name}: mean nits {({k: round(v, 2) for k, v in entry['mean_nits'].items()})}; bias "
                     f"{({k: (None if v['bias'] is None else round(v['bias'], 3)) for k, v in entry.get('against_path_tracer', {}).items()})}"
                     + ("; with air, so not against the path tracer" if entry.get("in_air") else "")
                     + (f"; hardware against software Lumen differ by {entry['hw_sw_mean_difference']:.2%}" if "hw_sw_mean_difference" in entry else ""))
        if entry.get("hw_sw_mean_difference", 1) < 1e-4:
            lines.append("  - hardware and software pictures are the same: hardware ray tracing was probably NOT active")
    s = result["speed"]
    lines += ["", "## Speed and memory (running game, 1920x1080, vsync off; median of the last 600 frames)", "", "| view, tracing, screen percentage | frame ms | GPU ms | footprint MB | steady |", "|---|---|---|---|---|"]
    lines += [f"| {k} | {v.get('FrameTime_ms')} | {v.get('GPUTime_ms')} | {v.get('footprint_mb')} | {v.get('steady')} |" for k, v in s["unreal"].items()]
    lines += ["", "Aether (same views, 1920x1080 output, radiance, no display pacing, median of the last 600 frames of about 70 s; upscaled: internal 1280x720). Unreal's runs above have a camera at rest; moving is 6 degrees a second.", "",
              "| view, camera, size | frame ms | p95 | GPU ms | footprint MB | steady |", "|---|---|---|---|---|---|"]
    lines += [f"| {name} | {r['frame_ms']:.1f} | {r['p95_ms']:.1f} | {r['gpu_ms']:.1f} | {r['footprint_mb']} | {r['steady']} |" for name, runs in s["aether"].items() for r in runs]
    lines += ["", f"Project caches, GB: {s['caches_gb']}", "", "## Facts the editor recorded", ""]
    lines += [f"- {k}: {v}" for k, v in result["facts"].items()]
    lines += ["", "## Steps that failed", ""] + ([f"- {k}: {v.strip().splitlines()[-1]}" for k, v in result["failed"].items()] or ["- none"])
    lines += ["", "## How the light was mapped", "", MAPPING_TEXT, "", "## Sheets", ""] + [f"- {p}" for p in result["sheets"]]
    return "\n".join(lines) + "\n"


MAPPING_TEXT = """- Units: metres to centimetres; axes measured from the imported bounds (facts above). dev.epicgames.com/documentation/unreal-engine/importing-assets-using-interchange-in-unreal-engine
- Sun: illuminance in lux = intensity; disc angle = source angle. Point: lumens (Unreal: cd = lm / 4 pi). Rect: lumens, cosine over the hemisphere (lm / pi). Emissive and sky: cd/m2. All: dev.epicgames.com/documentation/unreal-engine/using-physical-lighting-units-in-unreal-engine
- Spot: candela computed from our cone (lm / (2 pi ((1 - cos inner) + (cos inner - cos outer) / 2))), since Unreal's lumen rule uses the cone differently; the falloff between the two angles is each engine's own.
- Colour: Unreal does not normalise, so colour / max and intensity x max. Attenuation radius: the file's range.
- Sun of scenes with an atmosphere (village, starter): Aether's lux are at the ground under a sun overhead, Unreal's above the air, so Unreal is given lux x 1.2192 (computed from Aether's atmosphere.cpp).
- Air, in scenes with an atmosphere: on in both. Unreal: SkyAtmosphere and the height fog of its Basic level. Aether: `aerial_perspective` 1, with the haze near the ground. Clouds: in neither.
- Cameras for the numbers: tone curve amount, expand gamut and blue correction 0.
- The calibration planes above are the measured check of each."""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--work", required=True)
    p.add_argument("--gate-dir", required=True)
    p.add_argument("--aether-dir")
    p.add_argument("--truth-dir")
    p.add_argument("--report", help="default: <work>/report")
    p.add_argument("--film", help="Aether's recording of the village path (mp4, its record beside it as <name>_live.json); without it, no video")
    p.add_argument("--check", action="store_true")
    a = p.parse_args()
    load(a.gate_dir)
    report = a.report or os.path.join(a.work, "report")
    os.makedirs(report, exist_ok=True)
    side = Side(a.work, a.aether_dir or os.path.join(a.work, "aether"), a.truth_dir)
    checked = check(side)
    with open(os.path.join(report, "check.md"), "w") as f:
        f.write(check_text(checked))
    C.write_json(os.path.join(report, "check.json"), checked)
    if a.check:
        print(check_text(checked))
        return 0 if checked["ok"] else 1
    result = {"check": checked, "facts": side.state["facts"], "failed": side.state["failed"], "views": {}, "sheets": [], "row4": {},
              "motion": {"flicker": {}, "switch": {}}, "speed": {"unreal": {}, "aether": {}, "caches_gb": {}}}
    problems = []

    def part(name, work):
        try:
            work()
        except Exception as error:
            import traceback
            problems.append(name)
            result["failed"]["evaluation: " + name] = traceback.format_exc()

    part("still pictures", lambda: result.update(zip(("views", "sheets"), stills(side, report))))
    part("default pictures", lambda: result["sheets"].extend(defaults_sheets(side, report)))
    part("row 4", lambda: result.update(row4=row4(result["views"])))
    part("motion", lambda: result.update(motion=motion(side)))
    part("speed", lambda: result.update(speed=speed(side)))
    part("video", lambda: result["sheets"].extend(filter(None, [video(side, report, a.film)])))
    accepted = os.path.join(a.work, "ACCEPTED.txt")
    if os.path.exists(accepted) and not checked["ok"]:
        with open(accepted) as f:
            result["accepted"] = f.read().strip()
    with open(os.path.join(report, "report.md"), "w") as f:
        f.write(report_text(result))
    C.write_json(os.path.join(report, "report.json"), result)
    print(f"report: {os.path.join(report, 'report.md')}" + (f"; parts that failed: {problems}" if problems else ""))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
