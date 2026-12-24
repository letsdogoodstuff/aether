"""The estimator of halves.py on a case with a known answer: truth = a path tracer image (any picture would do),
U = truth + a known error, T1 and T2 = truth + noise of the size that image's standard error says, with fireflies.
python3 test_halves.py GATE_DIR REFERENCE.exr SCENE.json CAMERA [ROUNDS]"""
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, HERE)
import evaluate as E  # noqa: E402
import halves as H  # noqa: E402

WINDOWS = [1, 5, 9, 17]


def main(gate_dir, reference, scene, camera, rounds="40", second=None):
    E.load(gate_dir)
    M, io = E.M, E.io
    ch = io.read(reference)
    image, error = io.rgb(ch).astype(np.float64), ch["error.Y"].astype(np.float64)
    relative_all = error / np.maximum(image @ H.LUMA, 1e-9)
    if second:  # the two real halves: how many pixels stand far apart
        other = io.read_rgb(second).astype(np.float64)
        a, b = image @ H.LUMA, other @ H.LUMA
        apart = np.abs(a - b) / np.maximum((a + b) / 2, 1e-9)
        print("real halves, share of pixels further apart than 1 / 2 / 5 times their mean: " +
              " / ".join(f"{(apart > k).mean():.5f}" for k in (1.0, 1.5, 1.9)) + " (1, 1.5, 1.9 times; 2 is the most there is)")
        print(f"  pixels of one half above 5 times the other: {((a > 5 * b) | (b > 5 * a)).mean():.6f}")
    truth = H.smoothed(image, 9)  # the path tracer's image without its grain: the known answer must not be noisy itself
    luma = truth @ H.LUMA
    surface = ch["depth.Z"] < E.T.MISS
    s = 1 / float(luma[surface].mean())
    with open(scene) as f:
        regions = E.regions_of(json.load(f), camera)
    h, w = luma.shape
    masks = {r["name"]: M.polygon_mask(r["polygon"], h, w) for r in regions}
    union = np.logical_or.reduce(list(masks.values()))
    ys, xs = np.nonzero(union)
    t = truth[ys, xs]
    relative = relative_all[ys, xs]  # one half: the measured standard error
    colour = t * relative[:, None]
    # fireflies: 1 pixel in 500 gets a spike of 5 to 50 times its value; what they add on average is taken off all
    # pixels, so that a half stays unbiased, as a path tracer's mean is
    low, high = 5.0, 50.0

    def half(random):
        spike = (random.random(len(t)) < rate) * random.uniform(low, high, len(t))
        return t + colour * random.standard_normal(len(t))[:, None] + t * (spike - rate * (low + high) / 2)[:, None]

    wave = np.sin(xs / 37.0) * np.cos(ys / 23.0)
    cases = {"no error": t, "20 % too bright": 1.2 * t, "+-30 % in waves": t * (1 + 0.3 * wave)[:, None]}

    def full(values):
        image = np.zeros((h, w, 3))
        image[ys, xs] = values
        return image

    truth_full = full(t)
    for rate, (name, u) in [(rate, case) for rate in (0.002, 0.0) for case in cases.items()]:
        u_full = full(u)
        got = {r: [] for r in masks}
        name += f", fireflies on {rate:.1%} of pixels"
        for n in range(int(rounds)):
            random = np.random.default_rng(1000 + n)
            h1, h2 = full(half(random)), full(half(random))
            for r, mask in masks.items():
                got[r].append(([H.region(u_full, h1, h2, s, mask, resamples=200, window=k) for k in WINDOWS],
                               M.rel_mse(u_full, (h1 + h2) / 2, s, mask)))
        print(f"== U = truth, {name}; {rounds} noise draws")
        print(f"   {'region':16s} {'known':>8s} " + " ".join(f"{'window ' + str(k):>9s}" for k in WINDOWS) +
              f" {'spread':>8s} {'blocks':>8s} {'noise':>8s} {'plain':>8s}   (spread, blocks, noise: window {H.WINDOW})")
        for r, mask in masks.items():
            known = M.rel_mse(u_full, truth_full, s, mask)
            values = np.array([[g[0][i]["value"] for i in range(len(WINDOWS))] for g in got[r]])
            at = WINDOWS.index(H.WINDOW)
            print(f"   {r:16s} {known:8.4f} " + " ".join(f"{v:9.4f}" for v in values.mean(axis=0)) +
                  f" {values[:, at].std():8.4f} {np.mean([g[0][at]['blocks'] for g in got[r]]):8.4f} "
                  f"{np.mean([g[0][at]['noise'] for g in got[r]]):8.4f} {np.mean([g[1] for g in got[r]]):8.4f}")


if __name__ == "__main__":
    main(*sys.argv[1:])
