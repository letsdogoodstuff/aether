"""Stage 3 by region over several runs of ours (each a new engine process), beside one run of each Lumen.
python3 runs.py WORK GATE_DIR TRUTH_DIR AETHER_DIR [OLD_AETHER_DIR] ; writes <AETHER_DIR>/runs.json and runs.md"""
import glob
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, HERE)
import common as C  # noqa: E402
import evaluate as E  # noqa: E402
import halves as H  # noqa: E402

VIEWS = (("stage3", "main"), ("stage3", "room_b"), ("stage3_overlap", "main"))


def main(work, gate_dir, truth_dir, ours_dir, old_dir=None):
    E.load(gate_dir)
    M, io = E.M, E.io
    side = E.Side(work, os.path.join(work, "aether"), truth_dir)
    E.check(side)
    out, lines = {}, []
    for level, camera in VIEWS:
        path = sorted(glob.glob(os.path.join(truth_dir, f"{level}_{camera}_*.exr")), key=os.path.getmtime)[-1]
        stem = os.path.join(work, "refs", os.path.basename(path)[:-4])
        first, second, depth = io.read_rgb(stem + ".exr"), io.read_rgb(stem + ".half.exr"), io.read(path)["depth.Z"]
        truth = (first + second) / 2
        s = H.exposure_of(first, second, depth < E.T.MISS)
        h, w = depth.shape

        results = sorted(glob.glob(os.path.join(ours_dir, f"{level}.result.json")) + glob.glob(os.path.join(ours_dir, f"{level}.r*.result.json")))
        runs = []
        for result in results:
            made = C.read_json(result)
            key = next((k for k in made if k == f"flat720_{camera}" or k.startswith(f"flat720_{camera}_r")), None)
            if key:
                runs.append(io.read_rgb(made[key]["hdr"]))
        differ = [float(np.abs(M.luminance(a) - M.luminance(runs[0])).mean() / M.luminance(runs[0]).mean()) for a in runs[1:]]
        others = {}
        for tracing in C.TRACING:
            render = next(side.renders(level=level, camera=camera, style="flat", tracing=tracing, size=[1280, 720], frames=C.AVERAGED), None)
            others["lumen " + tracing] = side.unreal_nits(render)
        earlier = []  # the old build's runs of ours
        if old_dir:
            for result in sorted(glob.glob(os.path.join(old_dir, f"{level}.result.json")) + glob.glob(os.path.join(old_dir, f"{level}.r*.result.json"))):
                made = C.read_json(result)
                key = next((k for k in made if k == f"flat720_{camera}" or k.startswith(f"flat720_{camera}_r")), None)
                if key:
                    earlier.append(io.read_rgb(made[key]["hdr"]))
        # Lumen's other recordings of this view in the same editor session: not independent runs, but other moments
        moments = {}
        if (level, camera) == ("stage3", "main"):
            for tracing in C.TRACING:
                for kind in ("flicker", "switch"):
                    render = next((r for r in side.jobs.values() if r["kind"] == "render" and r["id"].startswith("stage3-main-" + kind) and r["tracing"] == tracing), None)
                    if render and render["key"] in side.state["done"]:
                        files = side.frames(render)
                        files = files if kind == "flicker" else files[:render["switch_at"]]
                        moments[f"lumen {tracing} {kind}"] = sum(M.luminance(io.read_rgb(f)) for f in files) / len(files) / side.gain
        view = out[f"{level}-{camera}"] = {"runs": len(runs), "run_difference_from_first": differ, "regions": {}}
        for region in E.regions_of(side.document(level), camera):
            mask = M.polygon_mask(region["polygon"], h, w)
            want = float(M.luminance(truth)[mask].mean())
            ratio = lambda image: float(M.luminance(image)[mask].mean() / want)
            one = lambda image: dict(H.region(image, first, second, s, mask), ratio=float(ratio(image) if image.ndim == 3 else image[mask].mean() / want))
            each = [one(image) for image in runs]
            entry = view["regions"][region["name"]] = {k: one(v) for k, v in others.items()}
            entry["ours"] = {"ratio": float(np.mean([e["ratio"] for e in each])), "ratio_std": float(np.std([e["ratio"] for e in each], ddof=1)),
                             "ratio_each": [e["ratio"] for e in each], "value": float(np.mean([e["value"] for e in each])),
                             "value_std": float(np.std([e["value"] for e in each], ddof=1)), "value_each": [e["value"] for e in each],
                             "worst_value": float(max(e["value"] for e in each)), "worst_ratio": float(max((e["ratio"] for e in each), key=lambda r: abs(r - 1))),
                             "blocks": float(np.mean([e["blocks"] for e in each])), "noise": float(np.mean([e["noise"] for e in each]))}
            if moments:
                entry["lumen_moments"] = {k: float(v[mask].mean() / want) for k, v in moments.items()}
            o = entry["ours"]
            if earlier:
                before = [one(image) for image in earlier]
                spread_of = lambda key: float(np.std([e[key] for e in before], ddof=1)) if len(before) > 1 else float("nan")
                entry["old"] = {"runs": len(before), "value": float(np.mean([e["value"] for e in before])), "value_std": spread_of("value"),
                                "ratio": float(np.mean([e["ratio"] for e in before])), "ratio_std": spread_of("ratio")}
            for tracing in C.TRACING:
                theirs = entry["lumen " + tracing]
                # a tie: the difference is within twice what the reference's noise and our runs' scatter explain
                spread = 2 * float(np.sqrt(o["blocks"] ** 2 + theirs["blocks"] ** 2 + o["value_std"] ** 2))
                gap = max(o["value"], 0) - max(theirs["value"], 0)  # the true value cannot be below 0
                entry["against " + tracing] = "not to be told apart" if abs(gap) <= spread else "better" if gap < 0 else "worse"
    lines = ["All engines against the same reference: the engine's path tracer (not Unreal's), one picture per view as two independent halves, the same exposure and formula for all.",
             "relMSE with the reference's noise taken out (overstates a known error by 0 to 60 %). 'not to be told apart': the difference is within twice the scatter of the reference and of our runs."]
    for name, view in out.items():
        lines += ["", f"## {name}: {view['runs']} runs; runs differ from the first by {', '.join(f'{d:.2%}' for d in view['run_difference_from_first'])} (mean |difference| / mean)", "",
                  "| region | relMSE ours (mean of runs, scatter) | worst run | mean/ref ours | worst | old build: relMSE, mean/ref | Lumen HW relMSE, mean/ref | Lumen SW | vs HW | vs SW |", "|---|---|---|---|---|---|---|---|---|---|"]
        for region, e in view["regions"].items():
            o = e["ours"]
            old = e.get("old")
            lines.append(f"| {region} | {o['value']:.4f} ± {o['value_std']:.4f} (ref ±{o['blocks']:.4f}) | {o['worst_value']:.4f} | {o['ratio']:.3f} ± {o['ratio_std']:.3f} | {o['worst_ratio']:.3f} | "
                         + (f"{old['value']:.4f} ± {old['value_std']:.4f}, {old['ratio']:.3f} ± {old['ratio_std']:.3f} ({old['runs']} runs)" if old else "-")
                         + "".join(f" | {e[k]['value']:.4f} ±{e[k]['blocks']:.4f}, {e[k]['ratio']:.3f}" for k in ("lumen hw", "lumen sw"))
                         + f" | {e['against hw']} | {e['against sw']} |")
            if "lumen_moments" in e:
                lines.append(f"|  ↳ Lumen's other recordings, mean/ref: " + ", ".join(f"{k[6:]} {v:.3f}" for k, v in e["lumen_moments"].items()) + " | | | | | | | | | |")
    C.write_json(os.path.join(ours_dir, "runs.json"), out)
    with open(os.path.join(ours_dir, "runs.md"), "w") as f:
        f.write("\n".join(lines) + "\n")
    print("\n".join(lines))


if __name__ == "__main__":
    main(*sys.argv[1:])
