"""Engine, path tracer, difference: one exposure and tone curve for both pictures of a row, labelled."""
import os

import numpy as np

import measure as T
from draw import diverging, grid, labelled, outline
from imageio import write_png
from metrics import luminance, tonemap


def difference(a, b, scale=0.5):
    """Signed luminance difference relative to the path tracer; full colour at +-scale. Floor: a tenth of the mean."""
    ya, yb = luminance(a), luminance(b)
    floor = max(0.1 * float(yb.mean()), 1e-9)
    return diverging(np.clip((ya - yb) / np.maximum(yb, floor) / scale, -1, 1))


def side_by_side(path, view, engine, truth, exposure, ev100, regions=()):
    def shown(image, label):
        out = tonemap(image, exposure)
        for r in regions:
            out = outline(out, r["polygon"], (0, 1, 0))
        return labelled(out, label)

    rows = []
    for name, a, b in (("beauty", engine["hdr"], truth["total"]), ("indirect light", engine["indirect"], truth["indirect"])):
        rows += [shown(a, f"engine {view} {name} ev{ev100:g}"), shown(b, f"path tracer {name} ev{ev100:g}"),
                 labelled(difference(a, b), "engine - truth, +-50% (red: engine brighter)")]
    write_png(path, grid(rows, 3))


def all_views(data, folder):
    written = []
    for view, record in data.get("images", {}).items():
        import rows as R
        engine = R.buffers(data, view)
        cam = data["cameras"][view]
        stem = os.path.join(folder, view.replace("/", "_"))
        if "sealed" in view:
            black = np.zeros_like(engine["hdr"])
            write_png(stem + ".png", grid([labelled(tonemap(engine["hdr"], cam["exposure_multiplier"]), f"engine {view} ev{cam['ev100']:g}"),
                                          labelled(black, "truth: black by construction"),
                                          labelled(np.clip(tonemap(engine["hdr"], cam["exposure_multiplier"] * 64), 0, 1),
                                                   "engine, 6 stops brighter")], 3))
        elif view in data.get("truth", {}):
            side_by_side(stem + ".png", view, engine, T.truth_buffers(data["truth"][view]), cam["exposure_multiplier"],
                         cam["ev100"], data["regions"].get(view, []))
        else:
            continue
        written.append(stem + ".png")
    return written
