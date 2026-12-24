"""The sky by counting: photons followed backwards from the eye through the air of shaders/atmosphere.slang, with every order of
scattering, the exact phase functions and the ground. No approximation but noise, printed with the values. It shares nothing
with the shader or with sky_reference.py except the coefficients. Prints the table that sky_test.cpp holds the engine against,
in nits for a sun that is white above the air and gives 100 klx on the ground when it is overhead.

It uses the memory that the GPU uses too, and slows down whatever is being measured there. So run it by hand under
tools/heavy.sh, in one process, and in pieces that do not keep others waiting: each argument is a direction, given as the
elevation of the sun, the elevation of the view and its azimuth from the sun. Without arguments it makes the whole table.
With "ground" for the view it gives the light of the sky on level ground, as a share of the sun's. The first argument may be
"range=100", the visual range in km, instead of 54.

    tools/heavy.sh uv run --with numpy tests/render/sky_photons.py 10,2,90 10,5,90 60,ground
"""
import math
import os
import sys

for library in ("OPENBLAS", "VECLIB", "OMP"): os.environ.setdefault(library + ("_MAXIMUM_THREADS" if library == "VECLIB" else "_NUM_THREADS"), "1")
import numpy as np

GROUND, TOP, EYE = 6360.0, 6460.0, 0.1  # km
ALBEDO = (0.402, 0.402, 0.402)
RAYLEIGH, OZONE = (5.802e-3, 13.558e-3, 33.1e-3), (0.650e-3, 1.881e-3, 0.085e-3)
RANGE = float(sys.argv.pop(1)[6:]) if sys.argv[1:] and sys.argv[1].startswith("range=") else 54.0
HAZE = tuple((3.912 / RANGE - RAYLEIGH[1]) * x for x in (0.759, 1, 1.337))
HAZE_ALBEDO, G = 0.92, 0.76
SUNS = (10, 20, 45, 70)
VIEWS = ((2, 90), (5, 90), (10, 90), (20, 90), (45, 90), (90, 90), (2, 180), (5, 180), (10, 180), (45, 180), (10, 30))  # elevation, azimuth from the sun
PHOTONS, ORDERS, NOISE = 1000, 12, 0.012  # in a batch, small enough for the cache; batches follow until their mean is this sure, or 600 of them


def direction(elevation, azimuth):
    e, a = math.radians(elevation), math.radians(azimuth)
    return np.array([math.cos(e) * math.cos(a), math.sin(e), math.cos(e) * math.sin(a)])


def extinction(h, c):
    return RAYLEIGH[c] * np.exp(-h / 8) + OZONE[c] * np.maximum(0, 1 - np.abs(h - 25) / 15) + HAZE[c] * np.exp(-h / 1.2)


def passes(p, d, end, c, steps=48):  # what comes through from p along d; short steps near p
    x = (np.arange(steps) + 0.5) / steps
    t, dt = end[:, None] * x**2, end[:, None] * 2 * x / steps
    q = p[:, None, :] + d[:, None, :] * t[..., None]
    return np.exp(-(extinction(np.maximum(np.linalg.norm(q, axis=2) - GROUND, 0), c) * dt).sum(1))


def ends(p, d):  # distances to space and to the ground
    r2, b = (p * p).sum(1), (p * d).sum(1)
    inside = b * b - r2 + GROUND**2
    return -b + np.sqrt(b * b - r2 + TOP**2), np.where((b < 0) & (inside >= 0), -b - np.sqrt(np.maximum(inside, 0)), np.inf)


def rayleigh(x): return 3 / (16 * math.pi) * (1 + x * x)
def haze(x): return 3 / (8 * math.pi) * (1 - G * G) * (1 + x * x) / ((2 + G * G) * (1 + G * G - 2 * G * x) ** 1.5)


def lift(p):  # a little above the ground
    r = np.linalg.norm(p, axis=1)
    return p * (np.maximum(r, GROUND + 1e-3) / r)[:, None]


def sunlit(p, sun, c):
    p = lift(p)
    s = np.tile(sun, (len(p), 1))
    top, ground = ends(p, s)
    return np.where(np.isfinite(ground), 0, passes(p, s, top, c))


def turned(d, x, phi):  # a direction at an angle with cosine x to d
    side = np.where(np.abs(d[:, 1:2]) < 0.9, [[0, 1.0, 0]], [[1.0, 0, 0]])
    u = np.cross(side, d)
    u /= np.linalg.norm(u, axis=1)[:, None]
    v = np.cross(d, u)
    return d * x[:, None] + (u * np.cos(phi)[:, None] + v * np.sin(phi)[:, None]) * np.sqrt(np.maximum(0, 1 - x * x))[:, None]


def sky(view, sun, c, random):
    """Radiance for a sun that gives 1 above the air. Without a view: the mean over the sky as level ground weighs it."""
    p, d, w = np.tile([0, GROUND + EYE, 0.0], (PHOTONS, 1)), np.tile([0, 1.0, 0] if view is None else view, (PHOTONS, 1)), np.ones(PHOTONS)
    if view is None: d = turned(d, np.sqrt(random.random(PHOTONS)), 2 * math.pi * random.random(PHOTONS))
    light = 0.0
    for order in range(ORDERS):
        top, ground = ends(p, d)
        end, down = np.minimum(top, ground), ground < top
        x = random.random(PHOTONS)
        t, density = end * x * x, 1 / (2 * end * np.maximum(x, 1e-9))
        q = p + d * t[:, None]
        h = np.maximum(np.linalg.norm(q, axis=1) - GROUND, 0)
        air, dust = RAYLEIGH[c] * np.exp(-h / 8), HAZE_ALBEDO * HAZE[c] * np.exp(-h / 1.2)
        reaches = w * passes(p, d, t, c) / density
        light += (reaches * (air * rayleigh(d @ sun) + dust * haze(d @ sun)) * sunlit(q, sun, c)).mean()
        onward, on_ground = reaches * (air + dust), np.zeros(PHOTONS)
        if down.any():
            hit = p[down] + d[down] * ground[down][:, None]
            up = hit / np.linalg.norm(hit, axis=1)[:, None]
            on_ground[down] = w[down] * passes(p[down], d[down], ground[down], c) * ALBEDO[c]
            light += (on_ground[down] / math.pi * np.maximum(up @ sun, 0) * sunlit(hit, sun, c)).sum() / PHOTONS
        # On from the air or from the ground, one of them, in proportion.
        share = on_ground / np.maximum(on_ground + onward, 1e-30)
        bounce = random.random(PHOTONS) < share
        u, phi = random.random(PHOTONS), 2 * math.pi * random.random(PHOTONS)
        a = 4 * u - 2
        cos_air = np.cbrt(a + np.sqrt(a * a + 1)) + np.cbrt(a - np.sqrt(a * a + 1))
        cos_dust = (1 + G * G - ((1 - G * G) / (1 - G + 2 * G * u)) ** 2) / (2 * G)  # Henyey-Greenstein, weighted below
        by_air = random.random(PHOTONS) < air / np.maximum(air + dust, 1e-30)
        x = np.clip(np.where(by_air, cos_air, cos_dust), -1, 1)
        d_next = turned(d, x, phi)
        weight = np.where(by_air, 1, haze(x) * 4 * math.pi * (1 + G * G - 2 * G * x) ** 1.5 / (1 - G * G))
        w_next, p_next = onward / np.maximum(1 - share, 1e-30) * weight, lift(q)
        if bounce.any():
            hit = p[bounce] + d[bounce] * ground[bounce][:, None]
            up = hit / np.linalg.norm(hit, axis=1)[:, None]
            d_next[bounce], w_next[bounce], p_next[bounce] = turned(up, np.sqrt(u[bounce]), phi[bounce]), on_ground[bounce] / share[bounce], up * (GROUND + 1e-3)
        p, d, w = p_next, d_next, w_next
    return light


def one(job):
    elevation, view, c = job
    random = np.random.default_rng([int(10 * x) + 900 for x in (elevation, *(view or ()))] + [c])
    towards = view and direction(*view)
    values = []
    while len(values) < 80 or len(values) < 600 and np.std(values) / math.sqrt(len(values) - 1) > NOISE * np.mean(values):
        values.append(sky(towards, direction(elevation, 0), c, random))
    return np.mean(values), np.std(values) / math.sqrt(len(values) - 1) / np.mean(values)


def luminance(x): return 0.2126 * x[0] + 0.7152 * x[1] + 0.0722 * x[2]


def sunlight(sun):  # what the air lets through
    p, d = np.array([[0, GROUND + EYE, 0]]), direction(sun, 0)[None]
    return [passes(p, d, ends(p, d)[0], c, 400)[0] for c in range(3)]


def on_ground(sun):  # light of the sky over that of the sun, noise
    got = [one((sun, None, c)) for c in range(3)]
    return math.pi * luminance([v for v, _ in got]) / (luminance(sunlight(sun)) * math.sin(math.radians(sun))), max(n for _, n in got)


def nits(sun, view):  # (red, green, blue), noise
    got = [one((sun, view, c)) for c in range(3)]
    return [1e5 * v / luminance(sunlight(90)) for v, _ in got], max(n for _, n in got)


if __name__ == "__main__":
    for a in sys.argv[1:]:
        if a.endswith(",ground"): print("sun at %s: the sky gives %.4f of the sun's light, noise %.1f %%" % (a.split(",")[0], *(x * y for x, y in zip(on_ground(float(a.split(",")[0])), (1, 100)))), flush=True)
    given = [tuple(map(float, a.split(","))) for a in sys.argv[1:] if not a.endswith(",ground")]
    for sun, elevation, azimuth in given or ([] if sys.argv[1:] else [(sun, *view) for sun in SUNS for view in VIEWS]):
        (r, g, b), noise = nits(sun, (elevation, azimuth))
        print(f"    {{{sun:g}, {elevation:g}, {azimuth:g}, {{{", ".join(f"{v:.0f}" if v > 99.5 else f"{v:.3g}" for v in (r, g, b))}}}}},  // noise {100 * noise:.1f} %", flush=True)
