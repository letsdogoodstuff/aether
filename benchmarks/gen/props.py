"""Furniture and decor built from closed parts that touch without interpenetrating. Origin: floor centre."""
import math
import random

import mesh as M


def table(w, d, h, mat, leg=0.06, top=0.04):
    parts = [M.box(-w / 2, w / 2, h - top, h, -d / 2, d / 2, mat)]
    for sx in (-1, 1):
        for sz in (-1, 1):
            cx, cz = sx * (w / 2 - leg), sz * (d / 2 - leg)
            parts.append(M.box(cx - leg / 2, cx + leg / 2, 0, h - top, cz - leg / 2, cz + leg / 2, mat))
    return M.merge(*parts)


def chair(mat, seat_mat=None):
    """Faces +Z; the back rest is at -Z."""
    seat_mat = seat_mat or mat
    parts = [M.box(-0.23, 0.23, 0.42, 0.47, -0.23, 0.23, seat_mat)]
    for sx in (-0.2, 0.2):
        for sz in (-0.2, 0.2):
            parts.append(M.box(sx - 0.022, sx + 0.022, 0, 0.42, sz - 0.022, sz + 0.022, mat))
        parts.append(M.box(sx - 0.022, sx + 0.022, 0.47, 0.82, -0.222, -0.178, mat))
    parts.append(M.box(-0.23, 0.23, 0.82, 0.94, -0.23, -0.17, mat))
    return M.merge(*parts)


def _noise(seed, amp, freq):
    rng = random.Random(seed)
    waves = []
    for _ in range(6):
        k = [rng.uniform(-1, 1) * freq for _ in range(3)]
        waves.append((k, rng.uniform(0, 6.283)))
    return lambda p: amp / 6 * sum(math.sin(k[0] * p[0] + k[1] * p[1] + k[2] * p[2] + ph) for k, ph in waves)


noise = _noise


def cushion(sx, sy, sz, mat, seed, step=0.02):
    return M.rounded_box(sx, sy, sz, min(sy, sz, sx) * 0.4, mat, step=step, bevel=6,
                         displace=noise(seed, 0.006, 28))


def sofa(wood, fabric, seed=1, seats=3, step=0.02):
    """Faces +Z. Depth 0.9 m, seat height 0.45 m."""
    sw = 0.66
    w = seats * sw
    parts = [M.box(-w / 2 - 0.18, w / 2 + 0.18, 0.08, 0.24, -0.45, 0.45, wood)]
    for sx in (-1, 1):
        for sz in (-0.38, 0.38):
            cx = sx * (w / 2 + 0.1)
            parts.append(M.box(cx - 0.03, cx + 0.03, 0, 0.08, sz - 0.03, sz + 0.03, wood))
        x0, x1 = sorted((sx * w / 2, sx * (w / 2 + 0.18)))
        parts.append(M.shift(M.rounded_box(x1 - x0, 0.42, 0.9, 0.07, fabric, step=step, bevel=6),
                             ((x0 + x1) / 2, 0.24, 0)))
    for i in range(seats):
        x = -w / 2 + sw * (i + 0.5)
        parts.append(M.shift(cushion(sw - 0.02, 0.2, 0.68, fabric, seed + i, step), (x, 0.248, 0.1)))
        parts.append(M.shift(cushion(sw - 0.02, 0.46, 0.2, fabric, seed + 10 + i, step), (x, 0.248, -0.35)))
    return M.merge(*parts)


def vase(mat, h, r, seed, seg=64, rings=24):
    rng = random.Random(seed)
    a, b, ph = rng.uniform(0.2, 0.45), rng.uniform(1.0, 2.0), rng.uniform(0, 3)
    prof = [(0, 0)]
    for k in range(rings + 1):
        t = k / rings
        prof.append((r * (0.65 + a * math.sin(b * math.pi * t + ph)), h * t))
    prof.append((0, h))
    return M.lathe(prof, mat, seg)


def plant(pot, leaf, stem, seed, leaves=500, nu=8, nv=12):
    """Potted plant about 1.2 m tall; leaves are separate thin solids around a stem."""
    rng = random.Random(seed)
    parts = [M.lathe([(0, 0), (0.14, 0), (0.2, 0.34), (0.17, 0.34), (0.16, 0.3), (0, 0.3)], pot, 96),
             M.shift(M.cylinder(0.014, 0.82, stem, 16), (0, 0.3, 0))]
    for i in range(leaves):
        y = 0.55 + 0.65 * (i + rng.random()) / leaves
        yaw = i * 2.39996 + rng.uniform(-0.3, 0.3)
        out = rng.uniform(0.04, 0.24)
        length, width = rng.uniform(0.07, 0.12), rng.uniform(0.03, 0.05)
        droop = rng.uniform(0.2, 0.9)
        d, s = (math.cos(yaw), 0.0, math.sin(yaw)), (-math.sin(yaw), 0.0, math.cos(yaw))

        def surf(u, v, y=y, d=d, s=s, out=out, length=length, width=width, droop=droop):
            along = out + length * u
            across = width * (v - 0.5) * (0.15 + 0.85 * math.sin(math.pi * (0.03 + 0.94 * u)))
            return (d[0] * along + s[0] * across, y - droop * length * u * u + 0.012 * abs(v - 0.5),
                    d[2] * along + s[2] * across)

        parts.append(M.sheet(nu, nv, surf, lambda u, v: 0.0006, leaf))
    return M.merge(*parts)


def bookshelf(wood, books, seed, width=2.4, shelves=5):
    """Faces +Z, depth 0.3 m. Returns (frame, books) meshes that touch."""
    rng = random.Random(seed)
    h, d, t, gap = 0.38, 0.3, 0.025, width / 2
    height = shelves * h + t
    frame = [M.cells([-gap - t, -gap, gap, gap + t], [0, height], [-d / 2, d / 2],
                     lambda x, y, z: (lambda n: wood) if abs(x) > gap else None)]
    for s in range(shelves + 1):
        frame.append(M.box(-gap, gap, s * h, s * h + t, -d / 2, d / 2, wood))
    items = []
    for s in range(shelves):
        x = -gap + 0.01
        while True:
            w = rng.uniform(0.018, 0.055)
            if x + w > gap - 0.01:
                break
            if rng.random() < 0.06:
                x += rng.uniform(0.05, 0.14)
                continue
            bh, bd = rng.uniform(0.2, 0.32), rng.uniform(0.17, 0.24)
            mat = books[rng.randrange(len(books))]
            items.append(M.shift(M.rounded_box(w, bh, bd, 0.006, mat, step=0.07, bevel=2),
                                 (x + w / 2, s * h + t, rng.uniform(-0.02, 0.04))))
            x += w + 0.0015
    return M.merge(*frame), M.merge(*items)


def curtain(mat, width, height, folds, seed, nu=150, nv=250, depth=0.04):
    """Hangs in the XY plane, facing +Z, bottom at y = 0, centred on x = 0."""
    ph = random.Random(seed).uniform(0, 6.28)

    def surf(u, v):
        a = depth * (0.6 + 0.4 * (1 - v))
        return ((u - 0.5) * width, v * height,
                a * math.sin(2 * math.pi * folds * u + ph + 0.6 * math.sin(3 * v + ph)))

    return M.sheet(nu, nv, surf, lambda u, v: 0.004, mat)
