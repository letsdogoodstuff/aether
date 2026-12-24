"""How far reflection_share in shaders/radiance/realtime/gi.slang is from the directional albedo of the surface model (shaders/brdf.slang:
GGX with the height-correlated Smith term, Schlick's Fresnel term at f0 = 0.04, and its compensation for many bounces), and the fit behind it.

    python3 reflection_share.py          the table of errors that the shader's comment names
    python3 reflection_share.py --fit    looks for the four numbers again

Needs numpy. The fit weighs the worst error from cosine 0.1 on, once for all surfaces and once for rough ones, the root of the mean square, and the mean over
all directions as a part of the share itself, which bounced light depends on most, for matte surfaces once more: their share is small, but it is
all that a black wall gives back. A fit that looked only at the size of the error gave matte surfaces a third too much (2026-12-24).
"""
import math
import re
import sys
from pathlib import Path

import numpy as np

SHADER = Path(__file__).resolve().parents[3] / "shaders/radiance/realtime/gi.slang"
F0 = 0.04


def albedo(cosine, roughness, n=200):
    """The light reflected of all that comes evenly from everywhere, seen under `cosine`: a mean over half vectors drawn as GGX has them."""
    a2 = roughness ** 4
    u, p = np.meshgrid((np.arange(n) + 0.5) / n, (np.arange(n) + 0.5) / n * 2 * np.pi)
    nh = np.sqrt((1 - u) / (1 + (a2 - 1) * u))
    vh = np.sqrt(np.maximum(1 - nh * nh, 0)) * np.cos(p) * math.sqrt(1 - cosine * cosine) + nh * cosine
    nl = 2 * vh * nh - cosine
    ok = (vh > 0) & (nl > 0)
    nl = np.where(ok, nl, 1)
    smith = 0.5 / (nl * np.sqrt(cosine * cosine * (1 - a2) + a2) + cosine * np.sqrt(nl * nl * (1 - a2) + a2))
    f = np.where(ok, smith * 4 * nl * vh / nh, 0)
    x = np.maximum(1 - vh, 0) ** 5
    a, b = (f * (1 - x)).mean(), (f * x).mean()
    return (F0 * a + b) * (1 + F0 * (1 / (a + b) - 1))


ROUGHNESS = np.linspace(0.05, 1, 24)
COSINE = (np.arange(40) + 0.5) / 40
R, C = np.meshgrid(ROUGHNESS, COSINE, indexing="ij")
EXACT = np.array([[albedo(c, r) for c in COSINE] for r in ROUGHNESS])


def share(p):
    return p[0] - p[1] * R ** 2 + p[2] * ((1 - C) ** 2 / (1 + p[3] * R ** 2)) ** 2


def means(e):
    """Over the hemisphere, for every roughness."""
    return (e * COSINE).sum(1) / COSINE.sum()


ROUGH, SEEN = R >= 0.5, C >= 0.1


def cost(p):
    e = share(p) - EXACT
    part = np.abs(means(e) / means(EXACT))
    return (np.abs(e * np.where(SEEN, 1, 0.3)).max() + np.abs(e[ROUGH & SEEN]).max() + 2 * math.sqrt((e * e * C).mean())
            + 0.4 * part.max() + 0.1 * part[-1])


def of_shader():
    body = SHADER.read_text().split("float reflection_share(")[1].split("}")[0]
    return [float(v) for v in re.findall(r"\d+\.\d+", body)]


def fit():
    best = (math.inf, None)
    for seed in range(3):
        g, p = np.random.default_rng(seed), np.array([0.04, 0.02, 0.9, 4.0])
        step, now = np.abs(p) * 0.3 + 0.02, cost(p)
        for i in range(6000):
            q = p + g.normal(size=4) * step * (g.random(4) < 0.5)
            if (c := cost(q)) < now:
                p, now = q, c
            elif i % 50 == 49:
                step *= 0.94
        best = min(best, (now, tuple(p)))
    return best[1]


if __name__ == "__main__":
    p = fit() if "--fit" in sys.argv else of_shader()
    e = share(p) - EXACT
    print("numbers", " ".join(f"{v:.4f}" for v in p))
    print("cosine     ", " ".join(f"{COSINE[i]:7.2f}" for i in range(0, len(COSINE), 5)))
    for i in range(0, len(ROUGHNESS), 4):
        print(f"rough {ROUGHNESS[i]:4.2f} ", " ".join(f"{e[i, j]:+7.3f}" for j in range(0, len(COSINE), 5)))
    print(f"worst from cosine 0.1 on {np.abs(e[SEEN]).max():.3f}, of rough surfaces {np.abs(e[SEEN & ROUGH]).max():.3f}, anywhere {np.abs(e).max():.3f}")
    part = 100 * means(e) / means(EXACT)
    print(f"mean over all directions, worst roughness {np.abs(means(e)).max():.4f}; in percent of the share, by roughness:",
          " ".join(f"{ROUGHNESS[i]:.2f}: {part[i]:+.0f}" for i in [*range(0, len(ROUGHNESS), 4), -1]))
