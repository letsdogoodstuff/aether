"""Builds benchmark scenes in a running engine through the command API, captures them and saves EXRs for benchmarks/compare.

    python3 tests/render/benchmarks.py --aether BIN --project DIR --out DIR [--modes fast,radiance] [--size 640x360]
        [--frames N] [--scenes cornell,window_room,emissive_room] [--repeat N] [--settings JSON]

There is no way to import a mesh by command yet, so scenes consist of the built-in shapes. Boxes are exact. Vases become
cylinders, the sculpture a plain sphere, and the painted sky of window_room a uniform one. Aether's dielectrics always
reflect 4 % at normal incidence, where the benchmark materials reflect nothing. `<out>/scenes` therefore gets the same
arrangement as benchmark files, with specular 0.5 (Cycles) and as `<name>_matte` with 0, for a reference of exactly what
was built. The shell's outer faces, not visible from inside, have the material of the inner ones.
"""
import argparse
import atexit
import json
import math
import os
import signal
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "benchmarks", "gen"))
sys.dont_write_bytecode = True
import mesh as M  # noqa: E402
import props as P  # noqa: E402
import scenes as BS  # noqa: E402

UNIFORM = [5000.0, 5800.0, 7500.0]
SHAPES = {}  # id of a mesh: how to build it from built-in shapes


def shape(mesh, kind, size, mat):
    SHAPES[id(mesh)] = (kind, size, mat, mesh)
    return mesh


original_icosphere = M.icosphere


def simple_vase(mat, h, r, seed, **_):
    return shape(M.cylinder(r, h, mat, 64), "cylinder", (2 * r, h, 2 * r), mat)


def simple_sphere(r, mat, level=4, displace=None, center_y=None):
    return shape(original_icosphere(r, mat, 5), "sphere", (2 * r, 2 * r, 2 * r), mat)


def variant(name, specular):
    keep = P.vase, M.icosphere
    P.vase, M.icosphere = simple_vase, simple_sphere
    try:
        s = BS.SCENES[name]()
    finally:
        P.vase, M.icosphere = keep
    if s.sky["type"] == "latlong":
        s.sky = {"type": "uniform", "radiance_nits": UNIFORM}
    for m in s.materials.values():
        if m["metallic"] == 0:
            m["specular"] = specular
    s.name = name + ("" if specular else "_matte")
    return s


def material_of(mesh, lo, hi):
    """The material of a cell's faces; if several, not that of the faces on the outside of the whole mesh."""
    area = {}
    low = [min(b[0][k] for b in mesh.boxes) for k in range(3)]
    high = [max(b[1][k] for b in mesh.boxes) for k in range(3)]
    for name, part in mesh.items():
        for t in range(0, len(part.i), 3):
            p = [part.p[part.i[t + k]] for k in range(3)]
            c = [sum(q[k] for q in p) / 3 for k in range(3)]
            if all(lo[k] - 1e-5 <= c[k] <= hi[k] + 1e-5 for k in range(3)):
                n = M.cross(M.sub(p[1], p[0]), M.sub(p[2], p[0]))
                inside = c[0] - (lo[0] + hi[0]) / 2, c[1] - (lo[1] + hi[1]) / 2, c[2] - (lo[2] + hi[2]) / 2
                if M.dot(n, inside) > 0:
                    k = max(range(3), key=lambda q: abs(n[q]))
                    outer = min(abs(c[k] - low[k]), abs(c[k] - high[k])) < 1e-5
                    area[name] = area.get(name, 0) + math.sqrt(M.dot(n, n)) / 2 * (1e-3 if outer else 1)
    return max(area, key=area.get) if area else None


def boxes_of(mesh):
    """Boxes with materials, joined where that keeps them boxes. Cells without a visible face are left out."""
    cells = [(list(lo), list(hi), material_of(mesh, lo, hi)) for lo, hi in mesh.boxes]
    cells = [c for c in cells if c[2]]
    merged = True
    while merged:
        merged = False
        for i in range(len(cells)):
            for j in range(len(cells)):
                if i == j or cells[i][2] != cells[j][2]:
                    continue
                a, b = cells[i], cells[j]
                for k in range(3):
                    o = [q for q in range(3) if q != k]
                    if abs(a[1][k] - b[0][k]) < 1e-6 and all(abs(a[e][q] - b[e][q]) < 1e-6 for e in (0, 1) for q in o):
                        a[1][k] = b[1][k]
                        del cells[j]
                        merged = True
                        break
                if merged:
                    break
            if merged:
                break
    return cells


def operations(s):
    ops = []

    def surface(name):
        m = s.materials[name]
        out = {"base_color": m["base_color"], "roughness": m["roughness"], "metallic": m["metallic"]}
        top = max(m["emissive_nits"])
        if top > 0:
            out.update(emissive_color=[v / top for v in m["emissive_nits"]], emissive_nits=top)
        return out

    for o in s.objects:
        mesh = s.meshes[o["mesh"]]
        ops.append({"op": "create", "path": "/" + o["name"], "as": "$" + o["name"],
                    "set": {"Transform": {"position": o["translation"], "rotation": o["rotation"]}}})
        if id(mesh) in SHAPES:
            kind, size, mat, _ = SHAPES[id(mesh)]
            parts = [(kind, [0, size[1] / 2, 0], size, mat)]
        else:
            parts = [("box", [(a + b) / 2 for a, b in zip(lo, hi)], [b - a for a, b in zip(lo, hi)], mat) for lo, hi, mat in boxes_of(mesh)]
        for i, (kind, at, size, mat) in enumerate(parts):
            ops.append({"op": "create", "path": f"part_{i}", "parent": "$" + o["name"],
                        "set": {"Transform": {"position": at, "scale": list(size)}, "MeshRenderer": {"mesh": "asset:" + kind}, "Material": surface(mat)}})

    def turned(direction, up):  # local -Z along direction
        r, u, f = BS_basis(direction, up)
        from scene import _quat_from_basis
        return _quat_from_basis(r, u, f)

    for l in s.lights:
        top = max(l["color"])
        color = [c / top for c in l["color"]]
        if l["type"] == "sun":
            d = M.mul(l["direction_to_sun"], -1)
            set_ = {"Transform": {"rotation": turned(d, (0, 1, 0))},
                    "DirectionalLight": {"lux": l["illuminance_lux"] * top, "color": color, "angular_diameter": math.radians(l["angular_diameter_deg"])}}
        else:
            set_ = {"Transform": {"position": l["position"], "rotation": turned(l["direction"], l["up"])},
                    "RectLight": {"width": l["width"], "height": l["height"], "nits": l["luminance_nits"] * top, "color": color, "range": 1000}}
        ops.append({"op": "create", "path": "/light_" + l["name"], "set": set_})
    if s.sky["type"] == "uniform":
        c = s.sky["radiance_nits"]
        # Any environment keeps the sky from being computed; it is not supported yet, and a uniform sky is shown.
        ops.append({"op": "create", "path": "/sky", "set": {"SkyLight": {"nits": max(c), "color": [v / max(c) for v in c], "environment": "asset:uniform"}}})
    return ops


def BS_basis(direction, up):
    f = M.norm(direction)
    r = M.norm(M.cross(f, up))
    return r, M.cross(r, f), f


class Client:
    def __init__(self, binary, project):
        os.makedirs(project, exist_ok=True)
        self.n = 0
        # An engine of its own: one that still runs for the project may be of an older build.
        self.folder = tempfile.TemporaryDirectory()
        self.p = subprocess.Popen([binary, "mcp", "--project", project, "--socket", os.path.join(self.folder.name, "s")], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "benchmarks", "version": "1"}})
        self.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        self.engine = self.command("status")[0]["pid"]
        atexit.register(self.stop)  # also after an error

    def stop(self):
        if self.engine:
            self.p.stdin.close()
            self.p.wait(10)
            os.kill(self.engine, signal.SIGTERM)
            self.engine = None

    def send(self, message):
        self.p.stdin.write(json.dumps(message) + "\n")
        self.p.stdin.flush()

    def rpc(self, method, params):
        self.n += 1
        self.send({"jsonrpc": "2.0", "id": self.n, "method": method, "params": params})
        r = json.loads(self.p.stdout.readline())
        assert r["id"] == self.n, r
        return r

    def call(self, tool, **args):
        r = self.rpc("tools/call", {"name": tool, "arguments": args})["result"]
        if r.get("isError"):
            raise SystemExit(f"{tool}: {json.dumps(r['structuredContent'])[:1500]}")
        return r["structuredContent"]

    def command(self, command, **args):
        r = self.call("aether_command", command=command, args=args)
        return r["result"], r.get("warnings", [])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--aether", required=True)
    ap.add_argument("--project", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--modes", default="fast,radiance")
    ap.add_argument("--scenes", default="cornell,window_room,emissive_room")
    ap.add_argument("--size", default="640x360")
    ap.add_argument("--frames", type=int, default=64)
    ap.add_argument("--repeat", type=int, default=1)
    ap.add_argument("--settings", default="{}")
    ap.add_argument("--buffers", default="final,hdr,direct,indirect,emissive,albedo,normal,depth")
    ap.add_argument("--suffix", default="")
    ap.add_argument("--write-only", action="store_true", help="only the scene files")
    a = ap.parse_args()
    w, h = map(int, a.size.split("x"))
    client = None if a.write_only else Client(a.aether, a.project)
    for name in a.scenes.split(","):
        for specular in (0.5, 0.0):
            s = variant(name, specular)
            s.write(os.path.join(a.out, "scenes"))
        if a.write_only:
            continue
        client.command("scene.new", discard=True)
        client.call("aether_apply", label=name, ops=operations(s))
        cam = s.cameras[0]
        for mode in a.modes.split(","):
            for turn in range(a.repeat):
                q, warnings = client.command("capture", view={"position": cam["position"], "look_at": cam["target"], "fov_y": {"deg": cam["vfov_deg"]}},
                                             width=w, height=h, frames=a.frames, exposure=cam["ev100"], buffers=a.buffers.split(","),
                                             settings={"mode": mode, **json.loads(a.settings)}, name=f"{name}_{mode}{a.suffix}")
                q["warnings"] = warnings
                with open(os.path.join(a.out, f"{name}_{mode}{a.suffix}.json"), "w") as f:
                    json.dump(q, f, indent=1)
                passes = " ".join(f"{k} {v:.2f}" for k, v in sorted(((p["name"], p["ms"]) for p in q["gpu"].get("passes", [])), key=lambda e: -e[1])[:14]) if isinstance(q["gpu"].get("passes"), list) else json.dumps(q["gpu"])
                print(name, mode, q["output_size"], "frames", q["frames"], "+", q.get("frames_before"), "nan", q["nan_pixels"], "drawn", json.dumps(q["drawn"]), "|", passes, "|", round(q["total_ms"]), "ms in all")
                if turn == 0 and warnings:
                    print("   warnings:", json.dumps(warnings)[:400])
    if client:
        client.stop()


if __name__ == "__main__":
    main()
