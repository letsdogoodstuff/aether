"""The gate on the picture the user sees (Renderer::live, through gate_live): the jobs, and what is computed from them.
Nothing here starts a process; run.py does, under tools/heavy.sh."""
import json
import math
import os
import shlex
import subprocess

import numpy as np

# ---------------------------------------------------------------- building gate_live

def build_commands(build):
    """The compile and link lines of window_bench from the build folder, turned into those of gate_live: the same flags
    and libraries, and no change to the build's own files."""
    lines = subprocess.run(["ninja", "-C", build, "-t", "commands", "window_bench"], capture_output=True, text=True,
                           timeout=60, check=True).stdout.splitlines()
    compile_line = next(l for l in lines if "tests/window/bench.cpp" in l and " -c " in l)
    link_line = next(l for l in lines if " -o tests/window/window_bench " in l)
    return compile_line, link_line


def rewrite(compile_line, link_line, source, out_dir):
    obj, program = os.path.join(out_dir, "gate_live.o"), os.path.join(out_dir, "gate_live")
    words = shlex.split(compile_line)
    if "ccache" in os.path.basename(words[0]):
        words = words[1:]
    out, skip = [], False
    for i, w in enumerate(words):
        if skip:
            skip = False
        elif w in ("-MF", "-MT"):
            skip = True
        elif w == "-MD":
            pass
        elif w == "-o":
            out += ["-o", obj]
            skip = True
        elif w == "-c":
            out += ["-c", source]
            skip = True
        else:
            out.append(w)
    link = shlex.split(link_line)
    if link[:2] == [":", "&&"]:
        link = link[2:]
    if "&&" in link:
        link = link[:link.index("&&")]
    link = [obj if w.endswith("bench.cpp.o") else program if w == "tests/window/window_bench" else w for w in link]
    if obj not in link or program not in link:
        raise RuntimeError("the link line of window_bench is not as expected: " + link_line[:300])
    return out, link, program


# ---------------------------------------------------------------- scenes and jobs

SIZE = (1280, 720)
UPSCALED = 2 / 3
SETTLE, AFTER, BEFORE_TURN = 300, 200, 60  # pictures before the lamp changes, after it, and of turning before that
TURN_DEG = 0.1  # per picture: 6 degrees a second at 60
FLICKER = 120
LEAK_EV100 = 8.0  # white is 307 nits, 6.5 % of the sunlit ground; one 8-bit step near black is under 0.1 nits
SWITCH_EV100 = 7.0  # white 154 nits; lamp-lit surfaces are near 10
LEAK_RUNS, LEAK_AT = 8, (31, 259)  # the 32nd picture, and the 260th, when the window has stopped improving (256)
# Room B of stage3_sealed is x 6.2 to 10.2, z 0 to 5, 2.8 high, behind a partition; its door is shut.
SEALED_VIEWS = {
    "far corner": ((9.9, 1.6, 3.9), (6.2, 0.9, 1.6), 58),
    "window side": ((9.8, 1.6, 0.5), (6.4, 0.8, 4.4), 62),
    "partition side": ((6.5, 1.6, 4.5), (9.8, 0.8, 0.6), 62),
    "floor corner": ((6.5, 1.5, 0.5), (10.0, 0.3, 4.6), 66),
}
OUTSIDE = ((16.0, 3.0, 9.0), (8.0, 1.0, 2.5), 60)  # for the pictures before a run


def pose(p):
    return {"position": list(p[0]), "look_at": list(p[1]), "fov_y": p[2]}


def lamp(lumens):
    return [{"op": "patch", "entity": "/light_lamp", "patch": {"PointLight": {"lumens": lumens}}}]


def switch_runs(position, target, fov, lumens, scales=(1.0, UPSCALED)):
    """A: settled with the lamp one way, then switched. B: settled the other way from the start, same camera, same
    pictures: what A should become. B2 is B after other pictures first: how far two such runs differ anyway."""
    runs = []
    total = SETTLE + AFTER
    for scale in scales:
        for motion, turn in (("still", 0.0), ("turning", TURN_DEG)):
            common = {"camera": pose((position, target, fov)), "ev100": SWITCH_EV100,
                      "settings": {"mode": "radiance", "resolution_scale": scale}, "pictures": total,
                      "turn_deg": turn, "turn_from": SETTLE - BEFORE_TURN, "blocks": [SETTLE - 1, total]}
            tag = f"{motion}_{'native' if scale == 1 else 'upscaled'}"
            for direction, first, then in (("off", lumens, 0), ("on", 0, lumens)):
                runs.append(dict(common, name=f"{tag}_{direction}_switch", before=lamp(first),
                                 events=[{"at": SETTLE, "ops": lamp(then)}], after=lamp(lumens),
                                 shown=[SETTLE - 1, SETTLE + 14, SETTLE + 127] if motion == "still" else []))
                steady = dict(common, name=f"{tag}_{direction}_steady", before=lamp(then), after=lamp(lumens),
                              whole=[SETTLE, SETTLE + FLICKER])
                runs.append(steady)
                if motion == "still" and scale == 1:
                    again = {k: v for k, v in steady.items() if k not in ("name", "whole")}
                    runs.append(dict(again, name=f"{tag}_{direction}_again", prelude={"camera": pose(OUTSIDE), "pictures": 37}))
    return runs


def leak_runs(views, control_ops=None, restore_ops=None, runs=LEAK_RUNS):
    """Each view `runs` times, each from a new renderer after 8 + 13 k pictures from outside. Then the controls."""
    out = []
    common = {"ev100": LEAK_EV100, "settings": {"mode": "radiance"}, "pictures": max(LEAK_AT) + 1,
              "also": list(LEAK_AT)}
    for n, (name, view) in enumerate(views.items()):
        for k in range(runs):
            out.append(dict(common, name=f"view{n}_run{k}", view=name, camera=pose(view),
                            prelude={"camera": pose(OUTSIDE), "pictures": 8 + 13 * k},
                            shown=[LEAK_AT[-1]] if k == 0 else []))
    first = next(iter(views.values()))
    for i, (name, ops) in enumerate((control_ops or {}).items()):
        out.append(dict(common, name=f"control{i}", control=name, camera=pose(first), before=ops, after=restore_ops,
                        prelude={"camera": pose(OUTSIDE), "pictures": 8}, shown=[LEAK_AT[-1]]))
    return out


def hall_ops():
    """A closed hall 24 m long, sun and sky outside: the far end is 23 m from the eye, where cells are large."""
    def box(name, center, size, color=(0.5, 0.5, 0.5)):
        return {"op": "create", "path": "/" + name, "set": {
            "MeshRenderer": {"mesh": "asset:box"}, "Transform": {"position": list(center), "scale": list(size)},
            "Material": {"base_color": list(color), "roughness": 0.9}}}
    sun = (0.35, 0.8, 0.45)  # towards the sun
    n = math.sqrt(sum(v * v for v in sun))
    d = [-v / n for v in sun]  # the light travels along -Z of the entity
    # the shortest turn from (0, 0, -1) to d
    axis = (d[1], -d[0], 0.0)
    w = 1 - d[2]
    q = [axis[0], axis[1], axis[2], w]
    q = [v / math.sqrt(sum(x * x for x in q)) for v in q]
    walls = [box("ground", (12, -0.6, 0), (80, 0.2, 60), (0.25, 0.22, 0.18)),
             box("floor", (12, -0.05, 0), (24.2, 0.1, 5.2)), box("ceiling", (12, 3.05, 0), (24.2, 0.1, 5.2)),
             box("wall_near", (-0.05, 1.5, 0), (0.1, 3, 5.2)), box("wall_far", (24.05, 1.5, 0), (0.1, 3, 5.2)),
             box("wall_left", (12, 1.5, -2.55), (24.2, 3, 0.1)), box("wall_right", (12, 1.5, 2.55), (24.2, 3, 0.1))]
    return walls + [
        {"op": "create", "path": "/sun", "set": {"Transform": {"rotation": q},
                                                 "DirectionalLight": {"lux": 100000, "cast_shadows": True}}},
        {"op": "create", "path": "/sky", "set": {"SkyLight": {"nits": 5000, "intensity": 1}}}]


HALL_VIEWS = {"23 m hall": ((1.0, 1.6, 0.0), (23.0, 1.2, 0.3), 58)}
HALL_CONTROL = {"ceiling away": [{"op": "patch", "entity": "/ceiling", "patch": {"Transform": {"position": [12, 30, 0]}}}]}
HALL_RESTORE = [{"op": "patch", "entity": "/ceiling", "patch": {"Transform": {"position": [12, 3.05, 0]}}}]

COMBINATIONS = [{"mode": m, "resolution_scale": s} for m in ("fast", "radiance") for s in (1.0, UPSCALED)]


def look_at_of(position, q, distance=10.0):
    """Where a camera with this rotation looks (along -Z)."""
    x, y, z, w = q
    forward = (-2 * (x * z + w * y), -2 * (y * z - w * x), -(1 - 2 * (x * x + y * y)))
    return [p + distance * f for p, f in zip(position, forward)]


# ---------------------------------------------------------------- reading

def read(stem):
    """What gate_live wrote for a run: info, block means and whole pictures, both by picture number."""
    with open(stem + ".json") as f:
        info = json.load(f)
    w, h = info["width"], info["height"]
    blocks = np.fromfile(stem + ".blocks", np.float32) if info["blocks"] else np.zeros(0, np.float32)
    info["block_means"] = dict(zip(info["blocks"], blocks.reshape(len(info["blocks"]), h // 16, w // 16))) if info["blocks"] else {}
    info["pictures"] = {}
    if info["whole"]:
        data = np.memmap(stem + ".luma", np.uint16, "r", shape=(len(info["whole"]), h, w))
        info["pictures"] = dict(zip(info["whole"], data))
    return info


def nits(ev100):
    """What 1 (white) of a linear picture stands for."""
    return 1.2 * 2 ** ev100


# ---------------------------------------------------------------- analysis

def switch_numbers(switch, goal, other, again=None, settle=SETTLE, after=AFTER):
    """All {picture: 16x16 block means}. switch: the run whose lamp changes before picture `settle`; goal and other:
    runs with the same camera that had the new and the old state all along. What is left of the change at picture t
    after the lamp's (1: the first with the new light) is |switch - goal| over |other - goal|, summed over the blocks
    that differ there by more than 2 % of the picture's mean. So a turning camera is measured against its own pose."""
    out = {"changed_share": 0.0, "frames": None, "never": False, "first_crossing": None, "left_128": None,
           "floor": None, "left_at_end": None, "remaining": []}
    left, shares, floor = [], [], []
    for t in range(1, after + 1):
        i = settle - 1 + t
        whole = np.abs(other[i] - goal[i])
        changed = whole > 0.02 * max(float(np.maximum(other[i], goal[i]).mean()), 1e-9)
        shares.append(float(changed.mean()))
        if shares[-1] < 0.02:  # too little of the picture changes to measure anything
            out["changed_share"] = shares[-1]
            return out
        total = float(whole[changed].sum())
        left.append(float(np.abs(switch[i] - goal[i])[changed].sum()) / total)
        if again is not None and t > after - 40:
            floor.append(float(np.abs(goal[i] - again[i])[changed].sum()) / total)
    above = [t for t, v in enumerate(left, 1) if v > 0.1]
    out["changed_share"] = float(np.mean(shares))
    out["first_crossing"] = next((t for t, v in enumerate(left, 1) if v <= 0.1), None)
    out["frames"] = None if above and above[-1] == after else (above[-1] + 1 if above else 1)
    out["never"] = out["frames"] is None
    out["left_128"] = left[127] if len(left) >= 128 else None
    out["left_at_end"] = left[-1]
    out["floor"] = float(np.mean(floor)) if floor else None
    out["remaining"] = [round(v, 4) for v in left]
    return out


def reproject(shape, yaw_from, yaw_to, fov_y_deg, forward):
    """For each pixel of the camera turned by yaw_from: where the same direction lands in the camera turned by yaw_to,
    as integer pixel coordinates (nearest) and whether that is inside. Cameras turn about the vertical at their own
    place, as camera_of in live.cpp."""
    h, w = shape
    back = -np.asarray(forward, float) / np.linalg.norm(forward)

    def basis(yaw):
        c, s = math.cos(yaw), math.sin(yaw)
        b = np.array([c * back[0] + s * back[2], back[1], c * back[2] - s * back[0]])
        r = np.array([b[2], 0.0, -b[0]])
        r /= np.linalg.norm(r)
        return r, np.cross(b, r), b

    half_v = math.tan(math.radians(fov_y_deg) / 2)
    half_h = half_v * w / h
    x = ((np.arange(w) + 0.5) / w * 2 - 1) * half_h
    y = (1 - (np.arange(h) + 0.5) / h * 2) * half_v
    r, u, b = basis(yaw_from)
    d = x[None, :, None] * r + y[:, None, None] * u - b
    r, u, b = basis(yaw_to)
    z = -(d @ b)
    px = np.floor(((d @ r) / z / half_h + 1) / 2 * w).astype(np.int64)
    py = np.floor((1 - (d @ u) / z / half_v) / 2 * h).astype(np.int64)
    inside = (z > 0) & (px >= 0) & (px < w) & (py >= 0) & (py < h)
    return np.clip(py, 0, h - 1), np.clip(px, 0, w - 1), inside


def box3(a, f):
    p = np.pad(a, 1, mode="edge")
    stack = [p[1 + dy:p.shape[0] - 1 + dy, 1 + dx:p.shape[1] - 1 + dx] for dy in (-1, 0, 1) for dx in (-1, 0, 1)]
    return f(np.stack(stack), axis=0)


def flicker_numbers(pictures, yaws=None, fov_y=None, forward=None, step=1):
    """Standard deviation over time of each point's linear light, over the pictures given ({number: uint16}). With yaws
    (radians by picture number) each picture is first brought to the view of the first, and only flat places count, where
    taking the nearest pixel changes nothing: elsewhere an edge would read as flicker."""
    numbers = sorted(pictures)[::step]
    first = numbers[0]
    h, w = pictures[first].shape
    total, square = np.zeros((h, w)), np.zeros((h, w))
    valid = np.ones((h, w), bool)
    reference = pictures[first].astype(np.float64) / 65535
    for n in numbers:
        a = pictures[n].astype(np.float64) / 65535
        if yaws is not None and yaws[n] != yaws[first]:
            py, px, inside = reproject((h, w), yaws[first], yaws[n], fov_y, forward)
            a = a[py, px]
            valid &= inside
        total += a
        square += a * a
    count = len(numbers)
    mean = total / count
    std = np.sqrt(np.maximum(square / count - mean * mean, 0) * count / max(count - 1, 1))
    clipped = reference >= 0.999
    if yaws is not None:
        flat = (box3(reference, np.max) - box3(reference, np.min)) <= 0.1 * np.maximum(box3(reference, np.mean), 2e-3)
        valid &= flat
    valid &= ~clipped
    level = max(float(mean[valid].mean()) if valid.any() else 0, 1e-9)

    def shown(v):  # sRGB levels of 255
        return 255 * np.where(v <= 0.0031308, v * 12.92, 1.055 * np.maximum(v, 1e-9) ** (1 / 2.4) - 0.055)

    levels = shown(np.clip(mean + std / 2, 0, 1)) - shown(np.clip(mean - std / 2, 0, 1))
    if not valid.any():
        return {"mean": None, "p99": None, "mean_levels": None, "p99_levels": None, "pixels": 0.0, "frames": count,
                "clipped": float(clipped.mean())}
    return {"mean": float(std[valid].mean() / level), "p99": float(np.percentile(std[valid], 99) / level),
            "mean_levels": float(levels[valid].mean()), "p99_levels": float(np.percentile(levels[valid], 99)),
            "pixels": float(valid.mean()), "frames": count, "clipped": float(clipped.mean())}


def leak_numbers(picture, ev100, outdoor, block=16):
    """Brightest 16x16 block and brightest pixel of a picture of a closed room, as shares of the sunlit ground outside."""
    a = picture.astype(np.float64) / 65535 * nits(ev100)
    h, w = a.shape[0] // block * block, a.shape[1] // block * block
    blocks = a[:h, :w].reshape(h // block, block, w // block, block).mean(axis=(1, 3))
    return {"block": float(blocks.max()) / outdoor, "pixel": float(a.max()) / outdoor, "mean": float(a.mean()) / outdoor,
            "pixel_clipped": bool(picture.max() >= 65535 * 0.999)}


def leak_summary(results):
    """results: [{"view", "run", "at", block, pixel, mean}]: the worst of all, and by view how many runs showed light."""
    if not results:
        return None
    worst = max(results, key=lambda r: r["block"])
    pixel = max(results, key=lambda r: r["pixel"])
    views = {}
    for r in results:
        v = views.setdefault(r["view"], {"runs": set(), "block": 0, "pixel": 0, "mean": 0, "over": set()})
        v["runs"].add(r["run"])
        for k in ("block", "pixel", "mean"):
            v[k] = max(v[k], r[k])
        if r["block"] >= 0.001:
            v["over"].add(r["run"])
    return {"share": worst["block"], "worst": {k: worst[k] for k in ("view", "run", "at")},
            "pixel": pixel["pixel"], "worst_pixel": {k: pixel[k] for k in ("view", "run", "at")},
            "views": {n: {"runs": len(v["runs"]), "runs_over_0.1%": len(v["over"]), "block": v["block"],
                          "pixel": v["pixel"], "mean": v["mean"]} for n, v in views.items()}}


# ---------------------------------------------------------------- frame times

STEADY = 0.05


def half_seconds(at, values):
    """Medians of consecutive half seconds; the last, shorter one is left out."""
    groups = {}
    for t, v in zip(at, values):
        groups.setdefault(int((t - at[0]) / 0.5), []).append(v)
    last = max(groups) if groups else 0
    return [float(np.median(g)) for k, g in sorted(groups.items()) if k < last and len(g) >= 3]


def timing_numbers(at, values):
    medians = half_seconds(at, values)
    if len(medians) < 3:
        return {"steady": False, "median": None, "p95": None, "p99": None, "spread": None}
    spread = max(medians) / max(min(medians), 1e-9) - 1
    return {"steady": spread <= STEADY, "median": float(np.median(values)), "p95": float(np.percentile(values, 95)),
            "p99": float(np.percentile(values, 99)), "spread": float(spread)}


def free_numbers(record):
    n = timing_numbers(record["at"], record["frame_ms"])
    n["gpu_ms"] = float(np.median(record["gpu_ms"])) if record["gpu_ms"] else None
    n["frames"] = len(record["frame_ms"])
    return n


def window_numbers(record):
    """The GPU time of each picture is what is steady or not: the intervals follow the display."""
    n = timing_numbers(record["at"], record["gpu_ms"])
    n.update(frames=len(record["at"]), fps=record["fps"], low_1_fps=record["low_1_fps"], pixels=record["pixels"],
             drawn=record["drawn"], hz=record["hz"], not_shown=record["not_shown"], display_times=record["display_times"],
             cpu_ms=float(np.median(record["cpu_ms"])) if record["cpu_ms"] else None,
             waited_ms=float(np.median(record["waited_ms"])) if record["waited_ms"] else None)
    return n
