"""Reference points for the tone curve: the Academy's own SDR output transform, and how close ours comes to it.

    python3 tests/render/tone_reference.py          compares the curve in shaders/display.slang with it
    python3 tests/render/tone_reference.py --cpp    prints the points that tests/render/tone_test.cpp holds
    uv run --with numpy --with scipy python tests/render/tone_reference.py --fit    finds the shader's constants again

What is evaluated is ACES 1.3 as published: the Reference Rendering Transform (RRT.ctl) followed by the output transform for
Rec. 709 at 100 nits with a dim surround (ODT.Academy.Rec709_100nits_dim.ctl), before its display encoding. This file is
derived from those CTL files, https://github.com/ampas/aces-dev/tree/v1.3, and so stands under their terms, which are in
tests/render/references/ACES_LICENSE.md. Nothing of it is part of the engine.
"""
import math
import sys

AP0 = ((0.73470, 0.26530), (0.0, 1.0), (0.00010, -0.07700), (0.32168, 0.33767))
AP1 = ((0.713, 0.293), (0.165, 0.830), (0.128, 0.044), (0.32168, 0.33767))
REC709 = ((0.64, 0.33), (0.30, 0.60), (0.15, 0.06), (0.3127, 0.3290))
BRADFORD = ((0.8951, 0.2664, -0.1614), (-0.7502, 1.7135, 0.0367), (0.0389, -0.0685, 1.0296))


# Matrices are tuples of rows and act on columns.
def mul(a, b):
    return tuple(tuple(sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)) for i in range(3))


def apply(m, v):
    return tuple(sum(m[i][k] * v[k] for k in range(3)) for i in range(3))


def inverse(m):
    (a, b, c), (d, e, f), (g, h, i) = m
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return ((e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det), \
           ((f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det), \
           ((d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det)


def xyz(x, y):
    return x / y, 1.0, (1 - x - y) / y


def to_xyz(p):
    columns = [xyz(*c) for c in p[:3]]
    m = tuple(tuple(columns[j][i] for j in range(3)) for i in range(3))
    s = apply(inverse(m), xyz(*p[3]))
    return tuple(tuple(m[i][j] * s[j] for j in range(3)) for i in range(3))


def adapt(source, target):
    a, b = apply(BRADFORD, xyz(*source)), apply(BRADFORD, xyz(*target))
    scale = tuple(tuple(b[i] / a[i] if i == j else 0.0 for j in range(3)) for i in range(3))
    return mul(inverse(BRADFORD), mul(scale, BRADFORD))


def between(source, target):
    return mul(inverse(to_xyz(target)), mul(adapt(source[3], target[3]), to_xyz(source)))


AP0_TO_AP1, AP1_TO_AP0 = between(AP0, AP1), between(AP1, AP0)
AP1_LUMINANCE = to_xyz(AP1)[1]
REC709_TO_AP0, AP1_TO_REC709, REC709_TO_AP1 = between(REC709, AP0), between(AP1, REC709), between(REC709, AP1)


def saturate(v, amount):
    y = sum(a * b for a, b in zip(AP1_LUMINANCE, v))
    return tuple(y + (c - y) * amount for c in v)


# ---- the tone scales: quadratic B-splines in the logarithms of input and output

RRT_LOW = (-4.0, -4.0, -3.1573765773, -0.4852499958, 1.8477324706, 1.8477324706)
RRT_HIGH = (-0.7185482425, 2.0810307172, 3.6681241237, 4.0, 4.0, 4.0)
ODT_LOW = (-1.6989700043, -1.6989700043, -1.4779, -1.2291, -0.8648, -0.4480, 0.0051800000, 0.4511080334, 0.9113744414, 0.9113744414)
ODT_HIGH = (0.5154386965, 0.8470437783, 1.1358, 1.3802, 1.5197, 1.5985, 1.6467, 1.6746091357, 1.6878733390, 1.6878733390)


def spline(x, low, high, knots, points, end_slope):
    lo, mid, hi = (math.log10(p[0]) for p in points)
    lx = math.log10(max(x, 2.0 ** -24))
    if lx <= lo:
        return points[0][1]
    if lx >= hi:
        return 10 ** (math.log10(points[2][1]) + end_slope * (lx - hi))
    a, b, c = (lo, mid, low) if lx < mid else (mid, hi, high)
    at = (knots - 1) * (lx - a) / (b - a)
    j = min(int(at), knots - 2)
    t = at - j
    p, q, r = c[j:j + 3]
    return 10 ** (t * t * (p / 2 - q + r / 2) + t * (q - p) + (p + q) / 2)


RRT_POINTS = ((0.18 * 2.0 ** -15, 0.0001), (0.18, 4.8), (0.18 * 2.0 ** 18, 10000.0))


def rrt_scale(x):
    return spline(x, RRT_LOW, RRT_HIGH, 4, RRT_POINTS, 0.0)


ODT_POINTS = ((rrt_scale(0.18 * 2 ** -6.5), 0.02), (rrt_scale(0.18), 4.8), (rrt_scale(0.18 * 2 ** 6.5), 48.0))


def odt_scale(x):
    return spline(x, ODT_LOW, ODT_HIGH, 8, ODT_POINTS, 0.04)


# ---- the transform

def basis(x, width):  # a cubic B-spline bump, 1 in the middle
    x = abs(x) * 4 / width
    return 0.0 if x >= 2 else (2 - x) ** 3 / 4 if x >= 1 else 1 - 1.5 * x * x + 0.75 * x ** 3


def aces(color):
    """Linear Rec. 709, middle grey at 0.18, to linear light of a Rec. 709 display, 0 to 1."""
    r, g, b = apply(REC709_TO_AP0, color)
    most, least = max(r, g, b), min(r, g, b)
    saturation = (max(most, 1e-10) - max(least, 1e-10)) / max(most, 1e-2)
    chroma = math.sqrt(max(b * (b - g) + g * (g - r) + r * (r - b), 0))
    yc = (r + g + b + 1.75 * chroma) / 3
    x = (saturation - 0.4) / 0.2
    s = (1 + math.copysign(1 - max(1 - abs(x / 2), 0) ** 2, x)) / 2
    gain = 0.05 * s
    glow = gain if yc <= 2 / 3 * 0.08 else 0 if yc >= 0.16 else gain * (0.08 / yc - 0.5)
    r, g, b = (c * (1 + glow) for c in (r, g, b))
    if not r == g == b:
        hue = math.degrees(math.atan2(math.sqrt(3) * (g - b), 2 * r - g - b))
        r += basis(hue, 135) * saturation * (0.03 - r) * (1 - 0.82)
    c = apply(AP0_TO_AP1, tuple(max(v, 0) for v in (r, g, b)))
    c = saturate(tuple(min(max(v, 0), 65504) for v in c), 0.96)
    c = apply(AP1_TO_AP0, tuple(rrt_scale(v) for v in c))
    c = apply(AP0_TO_AP1, c)
    c = tuple((odt_scale(v) - 0.02) / (48 - 0.02) for v in c)
    y = max(sum(a * b for a, b in zip(AP1_LUMINANCE, c)), 0)
    c = tuple(v * y ** (0.9811 - 1) if y > 0 else 0.0 for v in c)  # surround: luminance to a power, the same chromaticity
    c = apply(AP1_TO_REC709, saturate(c, 0.93))
    return tuple(min(max(v, 0.0), 1.0) for v in c)


def srgb(v):
    return v * 12.92 if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055


def linear(code):
    v = code / 255
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


def codes(c):
    return tuple(255 * srgb(min(max(v, 0), 1)) for v in c)


# ---- ours

STOP = 2.9  # our curve shows the light 1.54 stops brighter than ACES does; see display.slang


def shader_constants():
    import os
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "shaders", "display.slang")
    text = open(path).read()
    text = text[text.index("float3 filmic("):]
    text = text[:text.index("\n}")]
    import re
    rows = [[float(v) for v in m.split(",")] for m in re.findall(r"float3x3\(([^)]*)\)", text)]
    a = [float(re.search(rf"\b{n} = ([0-9.]+)", text).group(1)) for n in ("a", "b", "d", "e")]
    square = [tuple(tuple(m[3 * i:3 * i + 3]) for i in range(3)) for m in rows]
    return square[0], square[1], a


def ours(color, constants):
    """What the shader shows for `color` with the exposure's middle grey at 0.18, on the scale of aces()."""
    into, back, (a, b, d, e) = constants
    c = [v * (a * v + b) / (v * (d * v + e) + 1) for v in apply(into, color)]
    return tuple(min(max(v, 0), 1) for v in apply(back, c))


COLORS = {
    "white": (1, 1, 1), "red": (1, 0, 0), "green": (0, 1, 0), "blue": (0, 0, 1), "yellow": (1, 1, 0), "cyan": (0, 1, 1), "magenta": (1, 0, 1),
    "dark skin": tuple(map(linear, (115, 82, 68))), "light skin": tuple(map(linear, (194, 150, 130))), "foliage": tuple(map(linear, (87, 108, 67))),
    "sky": tuple(map(linear, (98, 122, 157))), "lamp": (1, 0.55, 0.2), "deep sky": (0.12, 0.3, 0.9),
}


def exposed(color, stops):  # the strongest channel is that many stops from 0.18
    return tuple(v / max(color) * 0.18 * 2.0 ** stops for v in color)


def oklab(c):
    l, m, s = (max(sum(a * b for a, b in zip(row, c)), 0) ** (1 / 3) for row in
               ((0.4122214708, 0.5363325363, 0.0514459929), (0.2119034982, 0.6806995451, 0.1073969566), (0.0883024619, 0.2817188376, 0.6299787005)))
    return (0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s, 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
            0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s)


def fit():
    """All constants together, by least squares in Oklab, weighted towards skin, sky and foliage, and in 8-bit codes for
    greys. The target is ACES, except that blue keeps its hue: ACES turns bright blue light violet."""
    import colorsys
    import numpy as np
    from scipy.optimize import least_squares
    many = [(tuple(map(linear, (255 * v for v in colorsys.hsv_to_rgb(k / 24, s, 1)))), 0.6) for k in range(24) for s in (1, 0.8, 0.5)]
    many += [(c, 2 if n in ("dark skin", "light skin", "foliage", "sky", "lamp", "deep sky") else 1) for n, c in COLORS.items() if n != "white"]
    seen, wanted, weight = [], [], []
    for color, w in many:
        _, a0, b0 = oklab(color)
        h0 = math.degrees(math.atan2(b0, a0))
        blue = max(0, 1 - abs((h0 + 96 + 180) % 360 - 180) / 45)
        for stops in range(-6, 8):
            v = exposed(color, stops)
            l, a, b = oklab(aces(v))
            if blue > 0:
                d = (math.degrees(math.atan2(b, a)) - h0 + 180) % 360 - 180
                h, chroma = math.radians(h0 + d * (1 - blue)), math.hypot(a, b) * (1 - 0.25 * blue * min(1, abs(d) / 45))
                a, b = chroma * math.cos(h), chroma * math.sin(h)
            seen.append(v), wanted.append((l, a, b)), weight.append(w)
    seen, wanted, weight = np.array(seen), np.array(wanted), np.array(weight)[:, None]
    greys = 0.18 * 2.0 ** np.arange(-8, 8.01, 0.25)
    grey_codes = np.array([codes(aces((g, g, g)))[0] for g in greys])
    lms = np.array(((0.4122214708, 0.5363325363, 0.0514459929), (0.2119034982, 0.6806995451, 0.1073969566), (0.0883024619, 0.2817188376, 0.6299787005)))
    lab = np.array(((0.2104542553, 0.7936177850, -0.0040720468), (1.9779984951, -2.4285922050, 0.4505937099), (0.0259040371, 0.7827717662, -0.8086757660)))

    def matrix(q):  # rows add up to 1, so greys stay grey
        return np.array(((1 - q[0] - q[1], q[0], q[1]), (q[2], 1 - q[2] - q[3], q[3]), (q[4], q[5], 1 - q[4] - q[5])))

    def curve(x, q):
        return x * (q[0] * x + q[1]) / (x * (q[2] * x + q[3]) + 1)

    def errors(q):
        shown = curve(np.maximum(seen @ matrix(q[:6]).T, 0), q[12:]) @ matrix(q[6:12]).T
        light = np.clip(shown, 0, 1)
        grey = np.clip(curve(greys, q[12:]), 1e-9, 1)
        grey = 255 * np.where(grey <= 0.0031308, grey * 12.92, 1.055 * grey ** (1 / 2.4) - 0.055)
        return np.concatenate((((np.cbrt(light @ lms.T) @ lab.T - wanted) * 100 * weight).ravel(), (grey - grey_codes) * 4,
                               (np.minimum(shown, 0) * 3).ravel(), np.minimum(q[:6], 0) * 300))

    start = [0.35, 0.05, 0.08, 0.02, 0.03, 0.11, -0.6, -0.07, -0.13, -0.01, -0.02, -0.12, 4.2, 0.09, 4.2, 1.8]
    q = least_squares(errors, start, x_scale="jac", max_nfev=600).x
    np.set_printoptions(precision=4, suppress=True)
    print(matrix(q[:6]), matrix(q[6:12]), "a, b, d, e", q[12:], sep="\n")


if __name__ == "__main__":
    if "--fit" in sys.argv:
        fit()
    elif "--cpp" in sys.argv:
        for name, color in COLORS.items():
            for s in range(-8, 9) if name == "white" else (-4, -2, 0, 2, 4, 6):
                v, c = exposed(color, s), codes(aces(exposed(color, s)))
                print("    {\"%s\", %d, {%s}, {%s}}," % (name, s, ", ".join(f"{x / STOP:.6g}f" if x else "0" for x in v), ", ".join(f"{x:.1f}" for x in c)))
    else:
        constants = shader_constants()
        print("8-bit sRGB codes: stops from 0.18, ACES, ours")
        for name, color in COLORS.items():
            print(name)
            for s in range(-8, 9):
                a, o = codes(aces(exposed(color, s))), codes(ours(exposed(color, s), constants))
                print(f"  {s:+d}  " + "  ".join(" ".join(f"{v:5.1f}" for v in c) for c in ((a[:1], o[:1]) if name == "white" else (a, o))))
