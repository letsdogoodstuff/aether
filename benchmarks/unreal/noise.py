"""Rows 4 and 7 per region: relMSE with the path tracer's noise taken out (halves.py; second halves in
<work>/refs/<name>.half.exr), its uncertainty, the plain relMSE, the relMSE of 8x8 block means and the ratio of the
mean luminances. python3 noise.py WORK GATE_DIR TRUTH_DIR"""
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, HERE)
import common as C  # noqa: E402
import evaluate as E  # noqa: E402
import halves as H  # noqa: E402


def blocks(a, n=8):
    h, w = a.shape[0] // n * n, a.shape[1] // n * n
    return a[:h, :w].reshape(h // n, n, w // n, n, *a.shape[2:]).mean(axis=(1, 3))


def main(work, gate_dir, truth_dir, newer=None):
    E.load(gate_dir)
    M, io = E.M, E.io
    side = E.Side(work, os.path.join(work, "aether"), truth_dir)
    E.check(side)  # sets the factor from nits to Unreal's values
    for level, camera in (("stage3", "main"), ("stage3", "room_b"), ("stage3_overlap", "main")):
        path = sorted(__import__("glob").glob(os.path.join(truth_dir, f"{level}_{camera}_*.exr")), key=os.path.getmtime)[-1]
        ch = io.read(path)
        mine = os.path.join(work, "refs", os.path.basename(path))  # a copy that may have been given more samples
        first = io.read_rgb(mine) if os.path.exists(mine) else io.rgb(ch)
        half_path = os.path.join(work, "refs", os.path.basename(path)[:-4] + ".half.exr")
        second = io.read_rgb(half_path) if os.path.exists(half_path) else None
        truth = first if second is None else (first + second) / 2
        s = H.exposure_of(first, first if second is None else second, ch["depth.Z"] < E.T.MISS)
        pictures = {}
        for tracing in C.TRACING:
            render = next(side.renders(level=level, camera=camera, style="flat", tracing=tracing, size=[1280, 720], frames=C.AVERAGED), None)
            image = render and side.unreal_nits(render)
            if image is not None:
                pictures["Lumen " + tracing] = image
        ours = side.aether.get("views", {}).get(f"{level}-{camera}")
        if ours and "flat720" in ours:
            pictures["Aether"] = io.read_rgb(ours["flat720"]["hdr"])
        if newer:  # a second set of our pictures, beside the first
            mine = C.read_json(os.path.join(newer, "manifest.json"))["views"].get(f"{level}-{camera}")
            if mine and "flat720" in mine:
                pictures["main"] = io.read_rgb(mine["flat720"]["hdr"])
        h, w = ch["depth.Z"].shape
        print(f"== {level} {camera}: {os.path.basename(path)}" + ("" if second is not None else "  (NO SECOND HALF: noise not taken out)"))
        for region in E.regions_of(side.document(level), camera):
            mask = M.polygon_mask(region["polygon"], h, w)
            small = blocks(mask.astype(np.float64)) > 0.999
            line = f"  {region['name']}"
            for name, image in pictures.items():
                line += f"\n      {name:9s}"
                if second is not None:
                    got = H.region(image, first, second, s, mask)
                    line += f" noise-free relMSE {got['value']:.4g} +- {got['blocks']:.2g} (noise alone {got['noise']:.2g})"
                coarse = M.rel_mse(blocks(image), blocks(truth), s, small) if small.any() else float("nan")
                ratio = float(M.luminance(image)[mask].mean() / M.luminance(truth)[mask].mean())
                line += f"  plain {M.rel_mse(image, truth, s, mask):.4g}  8x8 {coarse:.4g}  mean/reference {ratio:.3f}"
            print(line)


if __name__ == "__main__":
    main(*sys.argv[1:5])
