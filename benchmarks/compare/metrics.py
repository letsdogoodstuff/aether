"""Image and sequence metrics. Images are linear (h, w, 3) radiance; `exposure` is the scene's multiplier."""
import numpy as np

import flip

LUMA = np.array([0.2126, 0.7152, 0.0722])
EPS = 0.01  # relMSE denominator floor, in exposed units squared


def luminance(img):
    return img @ LUMA


def tonemap(img, exposure):
    """The fixed tone map: exposure, Narkowicz's ACES fit, sRGB encoding. Display values in [0, 1]."""
    x = np.maximum(img * exposure, 0)
    y = np.clip((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0, 1)
    return np.where(y <= 0.0031308, 12.92 * y, 1.055 * np.power(y, 1 / 2.4) - 0.055)


def rel_mse(test, ref, exposure, mask=None, trim=0.0):
    """Mean of (test - ref)^2 / (ref^2 + EPS) on exposed values. trim drops that fraction of the worst pixels."""
    a, b = test * exposure, ref * exposure
    e = np.mean((a - b) ** 2 / (b ** 2 + EPS), axis=-1)
    e = e[mask] if mask is not None else e.ravel()
    if trim:
        e = np.sort(e)[: max(1, int(round(len(e) * (1 - trim))))]
    return float(e.mean())


def luminance_bias(test, ref, mask=None):
    """(mean Y test - mean Y ref) / mean Y ref. None if the reference is black."""
    a, b = luminance(test), luminance(ref)
    if mask is not None:
        a, b = a[mask], b[mask]
    m = b.mean()
    return None if m <= 0 else float((a.mean() - m) / m)


def color_ratio(test, ref, mask=None):
    """Per-channel mean(test)/mean(ref), and the same with overall luminance divided out (hue shift only)."""
    a = test[mask] if mask is not None else test.reshape(-1, 3)
    b = ref[mask] if mask is not None else ref.reshape(-1, 3)
    ma, mb = a.mean(axis=0), b.mean(axis=0)
    if np.any(mb <= 0) or ma @ LUMA <= 0:
        return None, None
    ratio = ma / mb
    chroma = (ma / (ma @ LUMA)) / (mb / (mb @ LUMA))
    return ratio.tolist(), chroma.tolist()


def flip_map(test, ref, exposure, ppd=flip.DEFAULT_PPD):
    return flip.ldr_flip(tonemap(ref, exposure), tonemap(test, exposure), ppd)


def noise_estimate(a, b, exposure, counts=(1, 1)):
    """Noise of the merged image from two independent halves a and b (means over counts[0], counts[1] chunks).
    Var(a - b) = s2 (1/na + 1/nb) and the merged variance is s2 / (na + nb), per chunk variance s2."""
    na, nb = counts
    scale = (1 / (na + nb)) / (1 / na + 1 / nb)
    merged = (a * na + b * nb) / (na + nb)
    x, y, m = a * exposure, b * exposure, merged * exposure
    e = np.mean((x - y) ** 2 / (m ** 2 + EPS), axis=-1)
    trimmed = np.sort(e.ravel())[: int(e.size * 0.999)]
    mean_y = luminance(merged).mean()
    return {"rel_mse": float(e.mean() * scale), "rel_mse_trimmed_0.1pct": float(trimmed.mean() * scale),
            "relative_rmse_trimmed": float(np.sqrt(trimmed.mean() * scale)),
            "median_relative_std": float(np.median(np.sqrt(e * scale))),
            "halves_mean_luminance_difference": float(abs(luminance(a).mean() - luminance(b).mean()) /
                                                      max(mean_y, 1e-30))}


def polygon_mask(poly, h, w):
    """Pixels whose centre lies inside the polygon given in [0,1] image coordinates (even-odd rule)."""
    x = (np.arange(w) + 0.5) / w
    y = (np.arange(h) + 0.5) / h
    X, Y = np.meshgrid(x, y)
    inside = np.zeros((h, w), bool)
    for (x0, y0), (x1, y1) in zip(poly, poly[1:] + poly[:1]):
        if y0 == y1:
            continue
        crosses = (Y >= min(y0, y1)) & (Y < max(y0, y1))
        inside ^= crosses & (X < x0 + (Y - y0) * (x1 - x0) / (y1 - y0))
    return inside


# ------------------------------------------------------------------ sequences

def temporal_variance(frames, exposure, mask=None):
    """frames: (n, h, w, 3) from a static camera. Per-pixel variance of exposed luminance over time."""
    y = luminance(np.asarray(frames, np.float64)) * exposure
    var = y.var(axis=0, ddof=1)
    mean = y.mean(axis=0)
    rel = np.sqrt(var) / (mean + np.sqrt(EPS))
    if mask is not None:
        var, rel = var[mask], rel[mask]
    return {"mean_variance": float(var.mean()), "mean_relative_std": float(rel.mean()),
            "p95_relative_std": float(np.percentile(rel, 95))}


def convergence_frames(errors, tolerance):
    """First index from which every later error is within tolerance, or None."""
    n = None
    for i in range(len(errors) - 1, -1, -1):
        if errors[i] > tolerance:
            break
        n = i
    return n


def step_response(values, initial, final, fraction):
    """First index at which values have covered `fraction` of the way from initial to final and stay there."""
    span = final - initial
    if span == 0:
        return 0
    progress = [(v - initial) / span for v in values]
    return convergence_frames([fraction - p for p in progress], 0.0)


def ghosting(frames, references, exposure, mask):
    """Per-frame relMSE inside the mask (e.g. just behind a moving object) against per-frame references."""
    return [rel_mse(f, r, exposure, mask) for f, r in zip(frames, references)]


def _block_luminance(img, block):
    y = luminance(img)
    h, w = y.shape[0] // block * block, y.shape[1] // block * block
    return y[:h, :w].reshape(h // block, block, w // block, block).mean(axis=(1, 3))


def blotch(test, ref, block=8):
    """Low-frequency unevenness of HDR `test` against a converged `ref`, for lighting with small bright sources: the
    relative error of block means, less its median (an overall bias is not a blotch). Blocks darker than a tenth of the
    mean are judged against that tenth. No exposure or tone curve."""
    a, b = _block_luminance(test, block), _block_luminance(ref, block)
    error = (a - b) / np.maximum(b, max(0.1 * float(b.mean()), 1e-12))
    spread = np.abs(error - np.median(error))
    return {"rms": float(np.sqrt(np.mean(spread ** 2))), "p99": float(np.percentile(spread, 99))}


def block_flicker(frames, block=8):
    """Change over time of a static view's HDR frames: each block's standard deviation over its mean (at least a tenth of
    the frame's mean). No exposure or tone curve."""
    stack = np.stack([_block_luminance(f, block) for f in frames])
    mean = stack.mean(axis=0)
    relative = stack.std(axis=0, ddof=1) / np.maximum(mean, max(0.1 * float(mean.mean()), 1e-12))
    return {"rms": float(np.sqrt(np.mean(relative ** 2))), "p99": float(np.percentile(relative, 99))}
