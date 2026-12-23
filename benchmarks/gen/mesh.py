"""Procedural meshes. A Mesh is {material name: Part}. All shapes are closed solids with outward normals.
glTF conventions: metres, right-handed, +Y up."""
import math


class Part:
    __slots__ = ("p", "n", "uv", "i")

    def __init__(self):
        self.p, self.n, self.uv, self.i = [], [], [], []


class Mesh(dict):
    boxes = None  # [(lo, hi)] tight boxes of the solid parts, for overlap checks

    def solids(self):
        if self.boxes is not None:
            return self.boxes
        pts = [p for q in self.values() for p in q.p]
        return [([min(p[i] for p in pts) for i in range(3)], [max(p[i] for p in pts) for i in range(3)])]

    def part(self, mat):
        if mat not in self:
            self[mat] = Part()
        return self[mat]

    def triangles(self):
        return sum(len(q.i) // 3 for q in self.values())


def add(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def mul(a, s): return (a[0] * s, a[1] * s, a[2] * s)
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def norm(a):
    l = math.sqrt(dot(a, a))
    return (a[0] / l, a[1] / l, a[2] / l) if l > 0 else (0.0, 1.0, 0.0)


def box_uv(p, n):
    """One UV unit per metre, projected on the dominant normal axis."""
    ax, ay, az = abs(n[0]), abs(n[1]), abs(n[2])
    if ax >= ay and ax >= az:
        return (p[2], p[1])
    if ay >= az:
        return (p[0], p[2])
    return (p[0], p[1])


def _quad(part, c, n):
    """c: four corners counter-clockwise seen from the side n points to."""
    k = len(part.p)
    for q in c:
        part.p.append(q)
        part.n.append(n)
        part.uv.append(box_uv(q, n))
    part.i += [k, k + 1, k + 2, k, k + 2, k + 3]


def cells(xs, ys, zs, solid):
    """Watertight solid made of grid cells. solid(x, y, z) takes a cell centre and returns None (empty) or a
    function face_material(normal) -> material name. Only faces between solid and empty cells are emitted."""
    xs, ys, zs = (sorted(set(round(v, 6) for v in a)) for a in (xs, ys, zs))
    mid = lambda a: [(a[i] + a[i + 1]) / 2 for i in range(len(a) - 1)]
    cx, cy, cz = mid(xs), mid(ys), mid(zs)
    occ = {}
    for i, x in enumerate(cx):
        for j, y in enumerate(cy):
            for k, z in enumerate(cz):
                f = solid(x, y, z)
                if f is not None:
                    occ[i, j, k] = f
    m = Mesh()
    m.boxes = [([xs[i], ys[j], zs[k]], [xs[i + 1], ys[j + 1], zs[k + 1]]) for i, j, k in occ]
    for (i, j, k), f in occ.items():
        x0, x1, y0, y1, z0, z1 = xs[i], xs[i + 1], ys[j], ys[j + 1], zs[k], zs[k + 1]
        faces = (
            ((i + 1, j, k), (1, 0, 0), ((x1, y0, z1), (x1, y0, z0), (x1, y1, z0), (x1, y1, z1))),
            ((i - 1, j, k), (-1, 0, 0), ((x0, y0, z0), (x0, y0, z1), (x0, y1, z1), (x0, y1, z0))),
            ((i, j + 1, k), (0, 1, 0), ((x0, y1, z1), (x1, y1, z1), (x1, y1, z0), (x0, y1, z0))),
            ((i, j - 1, k), (0, -1, 0), ((x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1))),
            ((i, j, k + 1), (0, 0, 1), ((x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1))),
            ((i, j, k - 1), (0, 0, -1), ((x1, y0, z0), (x0, y0, z0), (x0, y1, z0), (x1, y1, z0))),
        )
        for nb, n, c in faces:
            if nb not in occ:
                n = (float(n[0]), float(n[1]), float(n[2]))
                _quad(m.part(f(n)), c, n)
    return m


def box(x0, x1, y0, y1, z0, z1, mat):
    return cells([x0, x1], [y0, y1], [z0, z1], lambda *_: (lambda n: mat))


def block(sx, sy, sz, mat):
    """Box with its origin at the centre of the bottom face."""
    return box(-sx / 2, sx / 2, 0, sy, -sz / 2, sz / 2, mat)


def smooth_normals(pos, idx):
    acc = [[0.0, 0.0, 0.0] for _ in pos]
    for t in range(0, len(idx), 3):
        a, b, c = idx[t], idx[t + 1], idx[t + 2]
        fn = cross(sub(pos[b], pos[a]), sub(pos[c], pos[a]))
        for v in (a, b, c):
            q = acc[v]
            q[0] += fn[0]; q[1] += fn[1]; q[2] += fn[2]
    return [norm(q) for q in acc]


def from_indexed(pos, idx, mat, normals=None):
    m = Mesh()
    q = m.part(mat)
    q.p, q.i = list(pos), list(idx)
    q.n = normals or smooth_normals(pos, idx)
    q.uv = [box_uv(p, n) for p, n in zip(q.p, q.n)]
    return m


def rounded_box(sx, sy, sz, r, mat, step=0.02, bevel=4, displace=None):
    """Welded box with rounded edges, origin at the centre of the bottom face. displace(p) -> metres along normal."""
    half = (sx / 2, sy / 2, sz / 2)
    r = min(r, min(half) * 0.98)

    def axis(h):
        inner = h - r
        n = max(1, int(math.ceil(2 * inner / step)))
        a = [-h + r * k / bevel for k in range(bevel)]
        a += [-inner + 2 * inner * k / n for k in range(n + 1)]
        a += [inner + r * k / bevel for k in range(1, bevel + 1)]
        return a

    ax = [axis(h) for h in half]
    index, pos, nrm, idx = {}, [], [], []

    def vert(key):
        v = index.get(key)
        if v is None:
            q = [ax[d][key[d]] for d in range(3)]
            c = [max(-(half[d] - r), min(half[d] - r, q[d])) for d in range(3)]
            n = norm((q[0] - c[0], q[1] - c[1], q[2] - c[2]))
            p = add(tuple(c), mul(n, r))
            v = index[key] = len(pos)
            pos.append(p)
            nrm.append(n)
        return v

    for d in range(3):
        u, w = (d + 1) % 3, (d + 2) % 3
        for side in (0, len(ax[d]) - 1):
            for a in range(len(ax[u]) - 1):
                for b in range(len(ax[w]) - 1):
                    def key(da, db):
                        k = [0, 0, 0]
                        k[d], k[u], k[w] = side, a + da, b + db
                        return tuple(k)
                    q = [vert(key(0, 0)), vert(key(1, 0)), vert(key(1, 1)), vert(key(0, 1))]
                    if side == 0:
                        q.reverse()
                    idx += [q[0], q[1], q[2], q[0], q[2], q[3]]
    if displace:
        pos = [add(p, mul(n, displace(p))) for p, n in zip(pos, nrm)]
        nrm = None
    pos = [(p[0], p[1] + half[1], p[2]) for p in pos]
    return from_indexed(pos, idx, mat, nrm)


def lathe(profile, mat, seg=64, radius_fn=None):
    """Surface of revolution about +Y. profile: [(radius, y)] from bottom axis to top axis, ends have radius 0.
    Flat caps and hard profile corners get separate normals where the profile turns more than 40 degrees."""
    assert profile[0][0] == 0 and profile[-1][0] == 0
    pos, idx, nrm = [], [], []
    seg_n = []
    for (r0, y0), (r1, y1) in zip(profile, profile[1:]):
        l = math.hypot(r1 - r0, y1 - y0)
        seg_n.append(((y1 - y0) / l, -(r1 - r0) / l))
    hard = math.cos(math.radians(40))
    for s, ((r0, y0), (r1, y1)) in enumerate(zip(profile, profile[1:])):
        def end_n(other):
            a = seg_n[s]
            if 0 <= other < len(seg_n):
                b = seg_n[other]
                if a[0] * b[0] + a[1] * b[1] > hard:
                    l = math.hypot(a[0] + b[0], a[1] + b[1])
                    return ((a[0] + b[0]) / l, (a[1] + b[1]) / l)
            return a
        na, nb = end_n(s - 1), end_n(s + 1)
        base = len(pos)
        for r, y, nn in ((r0, y0, na), (r1, y1, nb)):
            for k in range(seg):
                t = 2 * math.pi * k / seg
                rr = r * (radius_fn(t, y) if radius_fn and r > 0 else 1.0)
                pos.append((rr * math.cos(t), y, -rr * math.sin(t)))
                nrm.append(norm((nn[0] * math.cos(t), nn[1], -nn[0] * math.sin(t))))
        for k in range(seg):
            a, b = base + k, base + (k + 1) % seg
            c, d = a + seg, b + seg
            if r0 > 0:
                idx += [a, b, d]
            if r1 > 0:
                idx += [a, d, c]
    if radius_fn:
        nrm = None
        pos, idx = weld(pos, idx)
    used = sorted(set(idx))
    remap = {v: k for k, v in enumerate(used)}
    pos = [pos[v] for v in used]
    nrm = [nrm[v] for v in used] if nrm else None
    return from_indexed(pos, [remap[v] for v in idx], mat, nrm)


def weld(pos, idx):
    seen, out, remap = {}, [], []
    for p in pos:
        k = (round(p[0], 6), round(p[1], 6), round(p[2], 6))
        if k not in seen:
            seen[k] = len(out)
            out.append(p)
        remap.append(seen[k])
    tris = []
    for t in range(0, len(idx), 3):
        a, b, c = (remap[idx[t + j]] for j in range(3))
        if a != b and b != c and c != a:
            tris += [a, b, c]
    return out, tris


def cylinder(r, h, mat, seg=48):
    return lathe([(0, 0), (r, 0), (r, h), (0, h)], mat, seg)


def icosphere(r, mat, level=4, displace=None, center_y=None):
    t = (1 + 5 ** 0.5) / 2
    v = [norm(p) for p in ((-1, t, 0), (1, t, 0), (-1, -t, 0), (1, -t, 0), (0, -1, t), (0, 1, t), (0, -1, -t),
                           (0, 1, -t), (t, 0, -1), (t, 0, 1), (-t, 0, -1), (-t, 0, 1))]
    f = [(0, 11, 5), (0, 5, 1), (0, 1, 7), (0, 7, 10), (0, 10, 11), (1, 5, 9), (5, 11, 4), (11, 10, 2), (10, 7, 6),
         (7, 1, 8), (3, 9, 4), (3, 4, 2), (3, 2, 6), (3, 6, 8), (3, 8, 9), (4, 9, 5), (2, 4, 11), (6, 2, 10),
         (8, 6, 7), (9, 8, 1)]
    for _ in range(level):
        mids = {}

        def mid(a, b):
            k = (a, b) if a < b else (b, a)
            if k not in mids:
                mids[k] = len(v)
                v.append(norm(add(v[a], v[b])))
            return mids[k]

        g = []
        for a, b, c in f:
            ab, bc, ca = mid(a, b), mid(b, c), mid(c, a)
            g += [(a, ab, ca), (b, bc, ab), (c, ca, bc), (ab, bc, ca)]
        f = g
    cy = r if center_y is None else center_y
    pos = [add(mul(p, r + (displace(p) if displace else 0.0)), (0, cy, 0)) for p in v]
    return from_indexed(pos, [i for tri in f for i in tri], mat, None if displace else list(v))


def sheet(nu, nv, surface, thickness, mat):
    """Closed thin solid: surface(u, v) -> point on the mid-surface for u, v in [0, 1]; thickness(u, v) in metres.
    The front faces dP/du x dP/dv."""
    mid = [[surface(i / nu, j / nv) for i in range(nu + 1)] for j in range(nv + 1)]
    flat = [p for row in mid for p in row]
    grid = []
    for j in range(nv):
        for i in range(nu):
            a = j * (nu + 1) + i
            grid += [a, a + 1, a + nu + 2, a, a + nu + 2, a + nu + 1]
    nn = smooth_normals(flat, grid)
    half = [thickness((k % (nu + 1)) / nu, (k // (nu + 1)) / nv) / 2 for k in range(len(flat))]
    assert min(half) > 0
    front = [add(p, mul(n, t)) for p, n, t in zip(flat, nn, half)]
    back = [add(p, mul(n, -t)) for p, n, t in zip(flat, nn, half)]
    m = Mesh()
    q = m.part(mat)
    q.p = front + back
    q.n = list(nn) + [(-n[0], -n[1], -n[2]) for n in nn]
    off = len(flat)
    q.i = list(grid)
    for t in range(0, len(grid), 3):
        q.i += [off + grid[t], off + grid[t + 2], off + grid[t + 1]]
    loop = ([i for i in range(nu)] + [j * (nu + 1) + nu for j in range(nv)] +
            [nv * (nu + 1) + i for i in range(nu, 0, -1)] + [j * (nu + 1) for j in range(nv, 0, -1)])
    for a, b in zip(loop, loop[1:] + loop[:1]):
        c = (front[b], front[a], back[a], back[b])
        fn = norm(cross(sub(c[1], c[0]), sub(c[2], c[0])))
        _quad(q, c, fn)
    q.uv = [box_uv(p, n) for p, n in zip(q.p[:2 * off], q.n[:2 * off])] + q.uv
    return m


def merge(*meshes):
    out = Mesh()
    out.boxes = [b for m in meshes for b in m.solids()]
    for m in meshes:
        for mat, q in m.items():
            o = out.part(mat)
            k = len(o.p)
            o.p += q.p; o.n += q.n; o.uv += q.uv
            o.i += [k + v for v in q.i]
    return out


def shift(m, t):
    out = Mesh()
    out.boxes = [(list(add(lo, t)), list(add(hi, t))) for lo, hi in m.solids()]
    for mat, q in m.items():
        o = out.part(mat)
        o.p, o.n, o.uv, o.i = [add(p, t) for p in q.p], q.n, q.uv, q.i
    return out


def check(m, name):
    """Raise if the mesh is not a closed, consistently outward-oriented solid with sane normals."""
    ids, edges, volume, bad_n = {}, {}, 0.0, 0
    ntri = 0
    for q in m.values():
        local = []
        for p in q.p:
            k = (round(p[0], 5), round(p[1], 5), round(p[2], 5))
            local.append(ids.setdefault(k, len(ids)))
        for n in q.n:
            if abs(dot(n, n) - 1) > 1e-3:
                raise ValueError(f"{name}: non-unit normal")
        for t in range(0, len(q.i), 3):
            i, j, k = q.i[t:t + 3]
            a, b, c = q.p[i], q.p[j], q.p[k]
            fn = cross(sub(b, a), sub(c, a))
            if dot(fn, fn) < 1e-20:
                raise ValueError(f"{name}: degenerate triangle")
            ntri += 1
            if dot(fn, add(add(q.n[i], q.n[j]), q.n[k])) <= 0:
                bad_n += 1
            volume += dot(a, cross(b, c)) / 6
            for u, v in ((i, j), (j, k), (k, i)):
                e = (local[u], local[v])
                if e[0] == e[1]:
                    raise ValueError(f"{name}: collapsed edge")
                if e[0] < e[1]:
                    edges[e] = edges.get(e, 0) + 1
                else:
                    edges[e[1], e[0]] = edges.get((e[1], e[0]), 0) - 1
    open_edges = sum(1 for v in edges.values() if v)
    if open_edges:
        raise ValueError(f"{name}: not watertight, {open_edges} unmatched edges")
    if volume <= 0:
        raise ValueError(f"{name}: inward orientation (volume {volume})")
    if bad_n > ntri * 0.001:
        raise ValueError(f"{name}: {bad_n} of {ntri} triangles disagree with their normals")
