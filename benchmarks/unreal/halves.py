"""relMSE against a path tracer image with the path tracer's own noise taken out, from two independent halves of it.

value = mean over the region of (U - T1)(U - T2) / (M^2 + EPS), on exposed values, mean over channels; M is the mean of
(T1 + T2)/2 over the other 80 pixels of the 9 x 9 around the pixel. With M from the single pixel a noisy reference gives small denominators to the pixels
whose noise is downward, and U = truth comes out at 0.02 to 0.24 instead of 0 (test_halves.py).
The errors of T1 and T2 do not correlate, so in the numerator their noise averages out (the value may come out a
little below zero where U has no error). EPS is the benchmarks' own floor (compare/metrics.py, 0.01 in exposed units
squared; with the exposure 1 / mean luminance that is a tenth of the mean luminance, squared).

Two uncertainties (one standard deviation): "blocks", from resampling the region's 8x8 blocks (holds the noise and
also how unevenly the error is spread over the region), and "noise", from how far single pixels stand from their
9 x 9 neighbourhood (mostly the reference's noise, the part that more samples shrink)."""
import numpy as np

EPS = 0.01
LUMA = np.array([0.2126, 0.7152, 0.0722])


def exposure_of(t1, t2, surface):
    return 1 / max(float(((t1 + t2) / 2 @ LUMA)[surface].mean()), 1e-9)


WINDOW = 9  # pixels: the denominator's reference is the mean over this square. From single pixels it is biased (below)


def smoothed(image, window):
    """Mean over window x window pixels, per channel; the edges repeat."""
    if window <= 1:
        return image
    k = window // 2
    for axis in (0, 1):
        pad = [(k + 1, k) if i == axis else (0, 0) for i in range(image.ndim)]
        total = np.cumsum(np.pad(image, pad, mode="edge"), axis=axis, dtype=np.float64)
        n = image.shape[axis]
        image = (np.take(total, range(window, window + n), axis=axis) - np.take(total, range(0, n), axis=axis)) / window
    return image


def around(image, window):
    """The mean of the window's other pixels: the pixel's own noise stays out of its denominator. 1: the pixel itself."""
    return image if window <= 1 else (smoothed(image, window) * window ** 2 - image) / (window ** 2 - 1)


def region(u, t1, t2, exposure, mask, resamples=1000, seed=0, window=WINDOW):
    ys, xs = np.nonzero(mask)
    a, b1, b2 = (x[ys, xs].astype(np.float64) * exposure for x in (u, t1, t2))
    m = around((t1 + t2) / 2, window)
    below = (m[ys, xs] * exposure) ** 2 + EPS
    e = ((a - b1) * (a - b2) / below).mean(axis=1)
    # the noise alone: how far single pixels' values stand from the mean of the 9 x 9 around them
    every = (((u - t1) * exposure) * ((u - t2) * exposure) / ((m * exposure) ** 2 + EPS)).mean(axis=-1)
    residual = (every - smoothed(every, 9))[ys, xs]
    noise = float(np.sqrt((residual ** 2).sum()) / e.size)
    block = (ys // 8) * (mask.shape[1] // 8 + 1) + xs // 8
    _, index = np.unique(block, return_inverse=True)
    sums, counts = np.bincount(index, e), np.bincount(index)
    draws = np.random.default_rng(seed).integers(0, len(sums), (resamples, len(sums)))
    blocks = float((sums[draws].sum(axis=1) / counts[draws].sum(axis=1)).std())
    return {"value": float(e.mean()), "blocks": blocks, "noise": noise}
