"""Reference for the way from light to the screen: what Unreal shows, how ours compares, and which published steps explain it.

    python3 tests/render/tone_reference.py          compares shaders/display.slang and ACES with Unreal's cards
    python3 tests/render/tone_reference.py --cpp    prints the points that tests/render/tone_test.cpp holds
    uv run --with numpy --with scipy python tests/render/tone_reference.py --fit    finds the curve and the wider primaries again

references/unreal_cards.json holds 256 glowing cards as Unreal 5.8.4 showed them. With Blue Correction and Expand Gamut at 0 they
are ACES 1.3 as published, 1.54 stops brighter: aces() below is the Reference Rendering Transform (RRT.ctl) followed by the output
transform for Rec. 709 at 100 nits with a dim surround (ODT.Academy.Rec709_100nits_dim.ctl), before its display encoding. Blue
Correction is 0.6 (the setting's default, read from the editor) of the Academy's LMT.Academy.BlueLightArtifactFix.ctl. It is undone
after the curve, as one undoes a working matrix of one's own; both ways were tried, and the cards decided. For Expand Gamut stands
ordinary saturation times a response curve of brightness, picked among eight plain forms by its fit to the cards.
What was opened for this: Epic's page on colour grading, which says what the two settings are for, and the Academy's CTL files,
https://github.com/ampas/aces-dev/tree/v1.3. This file and the steps named in display.slang are derived from the latter and stand under
the terms in tests/render/references/ACES_LICENSE.md.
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


# ---- ours: what shaders/display.slang computes, with its constants read from it

def shader_constants():
    import os
    import re
    text = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "shaders", "display.slang")).read()
    text = text[text.index("float3 filmic("):]
    text = text[:text.index("\n}")]
    rows = {n: [float(v) for v in m.split(",")] for n, m in re.findall(r"float3x3 (\w+) = float3x3\(([^)]*)\)", text)}
    out = {n: tuple(tuple(m[3 * i:3 * i + 3]) for i in range(3)) for n, m in rows.items()}
    out["curve"] = [float(re.search(rf"\b{n} = ([0-9.]+)", text).group(1)) for n in ("a", "b", "d", "e")]
    out["half_way"] = float(re.search(r"\bhalf_way = ([0-9.]+)", text).group(1))
    return out


STOP = 2.9  # 1.54 stops: one is Unreal's exposure compensation, the rest was measured


def ours(color, k, gamut=True, blue=True):
    """What the shader shows for light with middle grey at 0.18, 0 to 1. Without `gamut` or `blue`, as with Unreal's settings at 0."""
    y_of = lambda v: sum(a * b for a, b in zip(AP1_LUMINANCE, v))
    c = apply(k["to_ap1"], color)
    if gamut:
        cube = max(y_of(c), 0) ** 3
        share = (max(c) - min(c)) / max(max(c), 1e-9) * cube / (cube + k["half_way"])
        c = tuple(v + (w - v) * share for v, w in zip(c, apply(k["wider"], c)))
    if blue:
        c = apply(k["less_blue"], c)
    c = tuple(max(v, 0) for v in c)
    r, g, b = apply(k["to_ap0"], c)
    most, least = max(r, g, b), min(r, g, b)
    saturation = max(most - max(least, 1e-10), 0) / max(most, 1e-2)
    hue = math.degrees(math.atan2(math.sqrt(3) * (g - b), 2 * r - g - b)) if most > least else 180
    pull = basis(hue, 135) * saturation * (0.03 - r) * 0.18
    c = saturate(tuple(max(v + pull * row[0], 0) for v, row in zip(c, AP0_TO_AP1)), 0.96)
    a, b, d, e = k["curve"]
    c = tuple(v * (a * v + b) / (v * (d * v + e) + 1) for v in (v * STOP for v in c))
    shown = apply(k["back"], c) if blue else apply(AP1_TO_REC709, saturate(c, 0.93))
    return tuple(min(max(v, 0), 1) for v in shown)


def cards():
    import json
    import os
    return json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "references", "unreal_cards.json")))


def light_of(d, r, j):
    return tuple(c * 0.18 * 2.0 ** d["stops"][j] for c in d["colours"][r])


def compare(title, d, kind, show):
    off = [[max(abs(a - b) for a, b in zip(codes(show(light_of(d, r, j))), d[kind][r][j])) for j in range(len(d["stops"]))] for r in range(len(d["names"]))]
    every = [abs(a - b) for r in range(len(d["names"])) for j in range(len(d["stops"])) for a, b in zip(codes(show(light_of(d, r, j))), d[kind][r][j])]
    worst = {n: round(max(o), 1) for n, o in zip(d["names"], off)}
    print(f"{title}: {sum(every) / len(every):.2f} of 255 on average, {max(every):.1f} at most\n   the most by colour: {worst}")


def fit():
    """The curve and the wider primaries, by least squares on all four sets of cards in 8-bit codes. The rest stays as published."""
    import numpy as np
    from scipy.optimize import least_squares
    d, start = cards(), shader_constants()
    where = {"shown": (True, True), "noblue": (True, False), "nogamut": (False, True), "neither": (False, False)}

    def constants(q):
        k = dict(start)
        k["curve"], k["half_way"] = [math.exp(v) for v in q[:4]], math.exp(q[4])
        k["wider"] = ((1 - q[5] - q[6], q[5], q[6]), (q[7], 1 - q[7] - q[8], q[8]), (q[9], q[10], 1 - q[9] - q[10]))
        return k

    def errors(q):
        k = constants(q)
        return np.array([a - b for kind, (gamut, blue) in where.items() for r in range(len(d["names"])) for j in range(len(d["stops"]))
                         for a, b in zip(codes(ours(light_of(d, r, j), k, gamut, blue)), d[kind][r][j])])

    w = start["wider"]
    first = [math.log(v) for v in (*start["curve"], start["half_way"])] + [w[0][1], w[0][2], w[1][0], w[1][2], w[2][0], w[2][1]]
    k = constants(least_squares(errors, first, loss="soft_l1", f_scale=2, max_nfev=60).x)
    print("a, b, d, e", [round(v, 4) for v in k["curve"]], "\nhalf_way", round(k["half_way"], 4), "\nwider", *(tuple(round(v, 4) for v in row) for row in k["wider"]), sep="\n")


if __name__ == "__main__":
    data = cards()
    if "--fit" in sys.argv:
        fit()
    elif "--cpp" in sys.argv:
        for r, name in enumerate(data["names"]):
            for j in range(16) if name == "grey" else (3, 5, 7, 8, 9, 10, 11, 12, 13, 14):
                print("    {\"%s\", %d, {%s}, {%s}}," % (name.replace("_", " "), data["stops"][j], ", ".join(f"{x:.6g}f" if x else "0" for x in light_of(data, r, j)),
                                                         ", ".join(f"{x:.1f}" for x in data["shown"][r][j])))
    else:
        found = shader_constants()
        compare("ACES as published, 1.54 stops brighter, against Unreal without Blue Correction and Expand Gamut", data, "neither", lambda c: aces(tuple(v * STOP for v in c)))
        compare("ours without both, against the same", data, "neither", lambda c: ours(c, found, False, False))
        compare("ours against Unreal's default", data, "shown", lambda c: ours(c, found))
        compare("ACES as published, 1.54 stops brighter, against Unreal's default", data, "shown", lambda c: aces(tuple(v * STOP for v in c)))
