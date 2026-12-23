"""Feeds every row made-up input, through the same code a real run uses. A wrong input must not pass. No GPU."""
import os
import re
import tempfile

import numpy as np

import gate_scene  # noqa: F401  (import errors show here)
import limits as L
import pictures
import rows as R
import timed
from imageio import write_exr, write_png

H, W = 72, 128
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def layers(rgb, prefix):
    return {prefix + c: rgb[..., i] for i, c in enumerate("RGB")}


def fill(value):
    return np.full((H, W, 3), value, float)


class Fake:
    def __init__(self, folder):
        self.folder = folder
        self.n = 0

    def path(self, ext):
        self.n += 1
        return os.path.join(self.folder, f"{self.n}.{ext}")

    def truth(self, indirect=100.0, noise=0.01):
        emission, analytic = fill(0), fill(300.0)
        total = emission + analytic + indirect
        ch = {**layers(total, ""), **layers(emission, "emission."), **layers(analytic, "analytic_diffuse."),
              **layers(fill(0), "analytic_specular."), **layers(fill(0.5), "albedo."),
              "depth.Z": np.full((H, W), 3.0), "error.Y": np.full((H, W), noise)}
        path = self.path("exr")
        write_exr(path, ch)
        return path

    def capture(self, **pictures_):
        images = []
        for name, value in pictures_.items():
            value = np.asarray(value, float)
            path = self.path("exr")
            write_exr(path, layers(value, "") if value.ndim == 3 else {"Y": value})
            images.append({"buffer": name, "exr": path})
        return {"images": images}

    def engine(self, scale=1.0):
        return self.capture(hdr=fill(300 + 100 * scale), indirect=fill(100 * scale), depth=np.full((H, W), 3.0),
                            albedo=fill(0.5), metallic=np.zeros((H, W)))

    def lit(self, scale=1.0, noise=0.01):
        cam = {"exposure_multiplier": 1 / 1000, "ev100": 6.0}
        region = [{"name": "floor", "polygon": [(0.1, 0.1), (0.5, 0.1), (0.5, 0.5), (0.1, 0.5)]}]
        return {"cameras": {"s/main": cam}, "regions": {"s/main": region}, "images": {"s/main": self.engine(scale)},
                "truth": {"s/main": self.truth(noise=noise)}}

    def sealed(self, light=0.0, spot=False, geometry=True):
        hdr = fill(0 if spot else light)
        if spot:  # one patch of light in an otherwise black room
            hdr[16:32, 16:32] = light
        cam = {"exposure_multiplier": 1 / (1.2 * 2 ** 6), "ev100": 6.0}
        return {"cameras": {"s_sealed/main": cam}, "regions": {}, "outdoor": 20000.0, "images": {"s_sealed/main": self.capture(
            hdr=hdr, depth=np.full((H, W), 3.0 if geometry else 0.0), albedo=fill(0.5 if geometry else 0.0))}}

    def controlled(self, control=1000.0, **kw):
        """The sealed room with its control capture: the door away, reading `control` nits."""
        data = self.sealed(**kw)
        data["controls"] = {"door away": self.sealed(control)["images"]["s_sealed/main"]}
        return data

    def frames(self, amplitude):
        rng = np.random.default_rng(1)
        out = []
        for _ in range(120):
            path = self.path("png")
            write_png(path, 0.5 + amplitude * (rng.random((16, 32, 3)) - 0.5))
            out.append(path)
        return out


def timing(ms, wall=None, windows=36, slow=(), runs=1):
    """Records as the capture command returns them; other passes take 3 ms, and the wall clock is what they all add up
    to unless said otherwise. `slow`: runs (from 0) in which the GPU turns 20 % slower half-way."""
    wall = ms + 3 if wall is None else wall
    record = lambda count, factor=1.0: {"frames": count, "total_ms": 500 + wall * count, "gpu": {
        "passes_ms": {"gi.trace": ms * 0.6 * factor, "gi.filter": ms * 0.4 * factor, "tonemap": 3.0},
        "frames_measured": count // 8, "frame_ms": ms + 3}}
    out = []
    for n in range(runs):
        run = {"long": [record(800), record(800)],
               "windows": [record(72, 1.2 if n in slow and i > windows // 2 else 1.0) for i in range(windows)]}
        if wall > 0:
            run["short"] = record(32)
        out.append(run)
    return {"timing": {"s/main": out}}


BENCH = "probes 20000 (adaptive wanted 3000), cells 1, waiting 0\n  gi.trace             median {0:6.3f}  p95 9\n  all gi.*   median 4.0 p95 5\n"
SWITCH = ("switched in frame 180: {0}% of the image changes, there from 100 to 20 nits; half of the change after 5 frames, "
          "90% after {1}, 98% after 90\n")


def cases(fake):
    """(what, row, data, expected verdict)."""
    P, B, X, U = L.PASS, L.BETWEEN, L.RETHINK, L.UNMEASURED
    bench = lambda ms: {"lab": {"bench": BENCH.format(ms)}}
    switch = lambda share, n: {"lab": {"switch": SWITCH.format(share, n)}}
    return [
        ("GI passes 4 ms, wall clock agrees", "gi_time", timing(4.0), P),
        ("GI passes 7 ms", "gi_time", timing(7.0), B),
        ("GI passes 9 ms", "gi_time", timing(9.0), X),
        ("timers 4 ms but 3 ms of the frame are not timed", "gi_time", timing(4.0, wall=10.0), B),
        ("timers without a wall clock", "gi_time", timing(4.0, wall=0), U),
        ("only 90 timed frames", "gi_time", timing(4.0, windows=10), U),
        ("the GPU slows down in the only run", "gi_time", timing(4.0, slow=(0,)), U),
        ("slows down in run 1, steady in run 2", "gi_time", timing(4.0, slow=(0,), runs=2), P),
        ("1.28 M rays in 4 ms", "ray_rate", bench(4.0), P),
        ("1.28 M rays in 8 ms", "ray_rate", bench(8.0), B),
        ("1.28 M rays in 14 ms", "ray_rate", bench(14.0), X),
        ("engine equals truth", "indirect", fake.lit(1.0), P),
        ("indirect light 12 % too dark", "indirect", fake.lit(0.88), B),
        ("indirect light 30 % too dark", "indirect", fake.lit(0.70), X),
        ("right picture, noisy truth", "indirect", fake.lit(1.0, noise=400.0), U),
        ("12 % too dark, without Lumen", "regions", fake.lit(0.88), U),
        ("even a perfect picture, without Lumen", "regions", fake.lit(1.0), U),
        ("black sealed room, control sees the opening", "leak", fake.controlled(), P),
        ("black sealed room without a control", "leak", fake.sealed(0.0), U),
        ("black sealed room, control dark too", "leak", fake.controlled(control=0.0), U),
        ("sealed room leaking 1.5 % of outdoor", "leak", fake.sealed(300.0), X),
        ("sealed room leaking 5 % of outdoor", "leak", fake.sealed(1000.0), X),
        ("one patch leaking 3 % in a black room", "leak", fake.sealed(600.0, spot=True), X),
        ("black picture of no room", "leak", fake.sealed(0.0, geometry=False), U),
        ("switch in 12 frames", "switch", switch(30, 12), P),
        ("switch in 30 frames", "switch", switch(30, 30), B),
        ("switch in 60 frames", "switch", switch(30, 60), X),
        ("switch never arrives", "switch", switch(30, -1), X),
        ("switch that changes nothing", "switch", switch(0, 1), U),
        ("flickering frames, without Lumen", "flicker", {"lab": {"flicker": fake.frames(0.4)}}, U),
    ]


def main():
    failures = []

    def check(ok, what):
        print(("ok   " if ok else "FAIL ") + what)
        if not ok:
            failures.append(what)

    with open(os.path.join(ROOT, "docs", "architecture", "radiance.md")) as f:
        document = f.read()
    section = document.split("## Stage 3 gate", 1)[1].split("\n## ", 1)[0]
    found = [tuple(c.strip() for c in l.strip().strip("|").split("|")) for l in section.splitlines() if l.startswith("|")]
    check([r for r in found if not re.fullmatch(r"-*", r[0])][1:] == list(L.TABLE.values()),
          "limits.py holds the table of radiance.md, word for word")

    with tempfile.TemporaryDirectory() as folder:
        fake = Fake(folder)
        for what, key, data, expected in cases(fake):
            got = R.evaluate(data, [key])[0]
            check(got["verdict"] == expected, f"{key:<9} {what}: {got['verdict']} ({got['result']})")
        for key in L.TABLE:
            check(R.evaluate({}, [key])[0]["verdict"] == L.UNMEASURED, f"{key:<9} nothing collected: not measured")
        dropped = R.gi_time(timing(4.0, slow=(0,), runs=2))["detail"]["views"]["s/main"]
        check(dropped["dropped"] == 1 and dropped["kept"] == 1, "gi_time   the dropped run is counted and kept in the report")
        loaded = timing(4.0)
        loaded["timing"]["s/main"][0]["disturbed"] = True
        check(R.gi_time(loaded)["verdict"] == L.UNMEASURED, "gi_time   a run beside known other load does not count")
        at = __import__("time").mktime((2026, 12, 23, 0, 1, 0, 0, 0, -1))
        import run
        check(run.overlaps(at - 30, at, "23:59:52-00:04:20") and not run.overlaps(at - 30, at, "23:44:42-23:45:38"),
              "gi_time   intervals of other load are matched across midnight")
        import run
        check(run.traffic_of("x\nmemwatch: disturbed, 30000 MB/s\n")[0] == "disturbed"
              and run.traffic_of("memwatch: quiet, 2 MB/s")[0] == "quiet" and run.traffic_of("")[0] == "not checked",
              "the traffic watch's verdict is read; silence is not quiet")
        log = [(t * 0.25, 1.0, 20000.0 if t < 20 else 1000.0) for t in range(200)]
        import measure
        check(measure.judge_traffic(log, 0, 50)[0] == "disturbed" and measure.judge_traffic(log, 6, 50)[0] == "quiet",
              "traffic is judged over the timed captures only")
        still = R.flicker({"lab": {"flicker": fake.frames(0.0)}})["detail"]["mean_levels"]
        moving = R.flicker({"lab": {"flicker": fake.frames(0.4)}})["detail"]["mean_levels"]
        check(still == 0 and moving > 5, f"flicker   number rises with flicker: {still:.3f} then {moving:.1f} levels")
        data = fake.lit(0.88)
        data["images"].update(fake.sealed(1000.0)["images"])
        data["cameras"].update(fake.sealed()["cameras"])
        check(len(pictures.all_views(data, folder)) == 2, "pictures of a lit view and of the sealed room are written")
    code = timed.run(["/bin/sh", "-c", "sleep 30 & wait"], 1)[0]
    check(code == 124, "a command over its time limit is ended with its children")
    print(f"{len(failures)} failures")
    return 1 if failures else 0
