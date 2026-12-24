"""What the host (run.py), the editor script (ue_batch.py) and the evaluation share. Standard library only: the editor's
Python has no numpy."""
import json
import math
import os
import shutil
import struct
import subprocess
from array import array

REPOSITORY = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# Where the scripts put what they make, unless told otherwise.
WORK = os.environ.get("AETHER_BENCH_WORK") or os.path.join(REPOSITORY, "build", "unreal")
VILLAGE_HELP = "folder of the village's export: village_day.json, village_evening.json, village_night.json, their .glb and the engine's project"
TRUTH_HELP = "folder of path tracer images as benchmarks/gate/run.py keeps them (<its --work>/references)"

LUMA = (0.2126, 0.7152, 0.0722)
FOV_ASPECT = 16 / 9
VIEWS = [  # in the order of value: scene, camera
    ("village_day", None), ("stage3", "main"), ("stage3", "room_b"), ("stage3_overlap", "main"),
    ("stage3_sealed", "main"), ("village_evening", None), ("village_night", None)]
SIZES = [(1280, 720), (1920, 1080)]
TRACING = ["hw", "sw"]  # Lumen hardware and software ray tracing
AVERAGED = 16  # frames of a still view that are averaged for the numbers
EYE_WARM = 600  # pictures at 60 a second before a picture with automatic exposure
WARM = 192  # frames rendered and discarded first (Aether: 64 + 64; Lumen's caches need time)
FLICKER_FRAMES, SWITCH_AT, SWITCH_AFTER = 120, 30, 60
CALIBRATION_BIAS = -8.0  # manual exposure of the pictures for numbers; the calibration measures what it does
EMISSIVE_CARD = 1000.0  # nits
CRITICAL_PRESSURE, MIN_FREE_GB = 4, 15


def read_json(path):
    with open(path) as f:
        return json.load(f)


def write_json(path, value):
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path + ".new", "w") as f:
        json.dump(value, f, indent=1)
    os.replace(path + ".new", path)


def free_gb(path):
    return shutil.disk_usage(path).free / 1e9


def memory_pressure():
    """1 normal, 2 warning, 4 critical (kern.memorystatus_vm_pressure_level); 1 if it cannot be asked."""
    try:
        return int(subprocess.run(["/usr/sbin/sysctl", "-n", "kern.memorystatus_vm_pressure_level"], capture_output=True,
                                  text=True, timeout=10).stdout.strip())
    except (OSError, ValueError, subprocess.TimeoutExpired):
        return 1


# ---------------------------------------------------------------- light and camera

def split_color(c):
    """Unreal does not normalise a light's colour: colour / max, and the intensity times max."""
    top = max(c) or 1.0
    return [v / top for v in c], top


def spot_candela(lumens, inner_deg, outer_deg):
    """As Aether: peak candela of a cone whose flux is `lumens`, falling off between the two half angles
    (engine/render/src/render_scene.cpp)."""
    ci, co = math.cos(math.radians(inner_deg)), math.cos(math.radians(outer_deg))
    ci = max(ci, co + 1e-4)
    return lumens / (2 * math.pi * ((1 - ci) + (ci - co) / 2))


def horizontal_fov(vfov_deg, aspect=FOV_ASPECT):
    return math.degrees(2 * math.atan(math.tan(math.radians(vfov_deg) / 2) * aspect))


def sub(a, b):
    return [x - y for x, y in zip(a, b)]


def norm(a):
    n = math.sqrt(sum(x * x for x in a))
    return [x / n for x in a]


def rotate(q, v):
    x, y, z, w = q
    cx, cy, cz = y * v[2] - z * v[1], z * v[0] - x * v[2], x * v[1] - y * v[0]
    tx, ty, tz = 2 * cx, 2 * cy, 2 * cz
    return [v[0] + w * tx + (y * tz - z * ty), v[1] + w * ty + (z * tx - x * tz), v[2] + w * tz + (x * ty - y * tx)]


# How Unreal's axes follow from the file's (metres, Y up, right handed): UE[i] = 100 * sign * file[axis]. Which one the
# importer uses is measured from the imported meshes' bounds, not assumed.
MAPPINGS = {
    "xzy": ((0, 1), (2, 1), (1, 1)),     # swap Y and Z
    "-zxy": ((2, -1), (0, 1), (1, 1)),   # forward -Z becomes +X
    "zxy-": ((2, 1), (0, -1), (1, 1)),
    "x-zy": ((0, 1), (2, -1), (1, 1)),
}


def to_ue(mapping, p, scale=100.0):
    return [scale * s * p[a] for a, s in MAPPINGS[mapping]]


def mapped_bounds(mapping, lo, hi):
    a, b = to_ue(mapping, lo), to_ue(mapping, hi)
    return [min(x, y) for x, y in zip(a, b)], [max(x, y) for x, y in zip(a, b)]


def which_mapping(found, expected, tolerance_cm=1.0):
    """found: {mesh: (lo, hi) in UE}, expected: {mesh: (lo, hi) in the file's axes}. The mapping under which every mesh
    fits, and the worst error of each candidate."""
    worst = {}
    for name in MAPPINGS:
        errors = [0.0]
        for mesh, (lo, hi) in found.items():
            a, b = mapped_bounds(name, *expected[mesh])
            errors.append(max(abs(x - y) for x, y in zip(lo + hi, a + b)) if mesh in expected else 1e9)
        worst[name] = max(errors)
    best = min(worst, key=worst.get)
    return (best if found and worst[best] <= tolerance_cm else None), worst


# ---------------------------------------------------------------- GLB: every node's mesh in world space

def read_glb(path):
    data = open(path, "rb").read()
    jlen = struct.unpack_from("<I", data, 12)[0]
    doc = json.loads(data[20:20 + jlen])
    blob = data[28 + jlen:]
    return doc, blob


def bake_glb(source, target):
    """Writes `target` with one mesh per node, its vertices moved to world space, and identity nodes, so that no rule of
    an importer about node transforms matters. Returns {node name: (lo, hi)} in the file's axes. Cameras are dropped."""
    doc, blob = read_glb(source)
    out_blob, views, accessors = bytearray(), [], []

    def put(raw, target_kind):
        views.append({"buffer": 0, "byteOffset": len(out_blob), "byteLength": len(raw)})
        if target_kind:
            views[-1]["target"] = target_kind
        out_blob.extend(raw)
        out_blob.extend(b"\0" * (-len(out_blob) % 4))
        return len(views) - 1

    def data_of(index):
        a = doc["accessors"][index]
        v = doc["bufferViews"][a["bufferView"]]
        code = {5121: "B", 5123: "H", 5125: "I", 5126: "f"}[a["componentType"]]
        width = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[a["type"]]
        size = array(code).itemsize * width
        start = v.get("byteOffset", 0) + a.get("byteOffset", 0)
        stride = v.get("byteStride", size)
        out = array(code)
        if stride == size:
            out.frombytes(blob[start:start + size * a["count"]])
        else:
            for i in range(a["count"]):
                out.frombytes(blob[start + i * stride:start + i * stride + size])
        return out, a

    def accessor(values, like, target_kind, bounds=None):
        entry = {"bufferView": put(values.tobytes(), target_kind), "componentType": like["componentType"],
                 "type": like["type"], "count": like["count"]}
        if like.get("normalized"):
            entry["normalized"] = True
        if bounds:
            entry["min"], entry["max"] = bounds
        accessors.append(entry)
        return len(accessors) - 1

    meshes, nodes, result = [], [], {}
    copied = {}  # accessors that do not depend on the node

    def keep(index, target_kind):
        if index not in copied:
            values, a = data_of(index)
            copied[index] = accessor(values, a, target_kind)
        return copied[index]

    def walk(i, parent):
        n = doc["nodes"][i]
        if "matrix" in n or "scale" in n and any(abs(s - 1) > 1e-6 for s in n["scale"]):
            raise ValueError("node " + n.get("name", str(i)) + " has a matrix or a scale; the exporter was to bake those")
        t, q = n.get("translation", [0, 0, 0]), n.get("rotation", [0, 0, 0, 1])
        place = lambda p: parent([a + b for a, b in zip(rotate(q, p), t)])
        direct = lambda d: parent_dir(parent, rotate(q, d))
        if "mesh" in n:
            prims, lo, hi = [], [1e30] * 3, [-1e30] * 3
            for prim in doc["meshes"][n["mesh"]]["primitives"]:
                p, pa = data_of(prim["attributes"]["POSITION"])
                moved = array("f")
                for k in range(0, len(p), 3):
                    moved.extend(place(p[k:k + 3]))
                own_lo = [min(moved[c::3]) for c in range(3)]
                own_hi = [max(moved[c::3]) for c in range(3)]
                lo, hi = [min(a, b) for a, b in zip(lo, own_lo)], [max(a, b) for a, b in zip(hi, own_hi)]
                attributes = {"POSITION": accessor(moved, pa, 34962, (own_lo, own_hi))}
                for key, index in prim["attributes"].items():
                    if key == "POSITION":
                        continue
                    if key in ("NORMAL", "TANGENT"):
                        values, a = data_of(index)
                        width = 3 if key == "NORMAL" else 4
                        turned = array("f", values)
                        for k in range(0, len(values), width):
                            turned[k:k + 3] = array("f", direct(values[k:k + 3]))
                        attributes[key] = accessor(turned, a, 34962)
                    else:
                        attributes[key] = keep(index, 34962)
                new = {"attributes": attributes, "indices": keep(prim["indices"], 34963)}
                if "material" in prim:
                    new["material"] = prim["material"]
                prims.append(new)
            name = n.get("name", f"node{i}")
            meshes.append({"name": name, "primitives": prims})
            nodes.append({"name": name, "mesh": len(meshes) - 1})
            result[name] = (lo, hi)
        for child in n.get("children", []):
            walk(child, place)

    def parent_dir(parent, d):
        o = parent([0, 0, 0])
        return [a - b for a, b in zip(parent(d), o)]

    for root in doc["scenes"][doc.get("scene", 0)]["nodes"]:
        walk(root, lambda p: list(p))
    out = {k: v for k, v in doc.items() if k not in ("nodes", "meshes", "accessors", "bufferViews", "buffers", "scenes",
                                                       "scene", "cameras")}
    for image in out.get("images", []):
        if "bufferView" in image:
            v = doc["bufferViews"][image["bufferView"]]
            image["bufferView"] = put(blob[v.get("byteOffset", 0):v.get("byteOffset", 0) + v["byteLength"]], None)
        elif "uri" in image and not image["uri"].startswith("data:"):
            image["uri"] = os.path.relpath(os.path.join(os.path.dirname(source), image["uri"]), os.path.dirname(target))
    out.update(scene=0, scenes=[{"nodes": list(range(len(nodes)))}], nodes=nodes, meshes=meshes, accessors=accessors,
               bufferViews=views, buffers=[{"byteLength": len(out_blob)}])
    text = json.dumps(out, separators=(",", ":"), sort_keys=True).encode()
    text += b" " * (-len(text) % 4)
    os.makedirs(os.path.dirname(target), exist_ok=True)
    with open(target, "wb") as f:
        f.write(struct.pack("<4sII", b"glTF", 2, 28 + len(text) + len(out_blob)))
        f.write(struct.pack("<I4s", len(text), b"JSON") + text)
        f.write(struct.pack("<I4s", len(out_blob), b"BIN\0") + out_blob)
    return result


def write_uniform_glb_plane(path, name, half, y=0.0, material="card"):
    """A square facing +Y, for the calibration."""
    pos = array("f", [-half, y, -half, -half, y, half, half, y, half, half, y, -half])
    nrm = array("f", [0, 1, 0] * 4)
    uv = array("f", [0, 0, 0, 1, 1, 1, 1, 0])
    idx = array("I", [0, 1, 2, 0, 2, 3])
    blob = pos.tobytes() + nrm.tobytes() + uv.tobytes() + idx.tobytes()
    doc = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"name": name, "mesh": 0}],
           "meshes": [{"name": name, "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
           "materials": [{"name": material}], "buffers": [{"byteLength": len(blob)}],
           "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 48}, {"buffer": 0, "byteOffset": 48, "byteLength": 48},
                           {"buffer": 0, "byteOffset": 96, "byteLength": 32}, {"buffer": 0, "byteOffset": 128, "byteLength": 24}],
           "accessors": [{"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3", "min": [-half, y, -half], "max": [half, y, half]},
                         {"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"},
                         {"bufferView": 2, "componentType": 5126, "count": 4, "type": "VEC2"},
                         {"bufferView": 3, "componentType": 5125, "count": 6, "type": "SCALAR"}]}
    text = json.dumps(doc).encode()
    text += b" " * (-len(text) % 4)
    with open(path, "wb") as f:
        f.write(struct.pack("<4sII", b"glTF", 2, 28 + len(text) + len(blob)))
        f.write(struct.pack("<I4s", len(text), b"JSON") + text)
        f.write(struct.pack("<I4s", len(blob), b"BIN\0") + blob)
    return {name: ([-half, y, -half], [half, y, half])}


# ---------------------------------------------------------------- calibration: scenes with a known answer

ALBEDO = 0.5


def rect_irradiance_factor(a, b, h):
    """Share of pi L that a parallel a x b rectangle at distance h above its centre gives (view factor from a point
    below the centre: four corner rectangles)."""
    x, y = a / 2 / h, b / 2 / h
    corner = (x / math.sqrt(1 + x * x) * math.atan(y / math.sqrt(1 + x * x)) +
              y / math.sqrt(1 + y * y) * math.atan(x / math.sqrt(1 + y * y))) / (2 * math.pi)
    return 4 * corner


def calibration_scenes():
    """{name: (scene document in the benchmarks' format, expected nits at the middle of the picture)}. A plane under one
    light, seen from 2 m above. Only direct light reaches it."""
    down = {"name": "main", "position": [0.0, 2.0, 0.001], "target": [0, 0, 0], "up": [0, 0, -1], "vfov_deg": 30.0, "ev100": 0.0}
    mat = lambda emissive: {"card": {"base_color": [ALBEDO] * 3 if not emissive else [0, 0, 0], "roughness": 1.0, "metallic": 0.0,
                                     "specular": 0.0, "emissive_nits": [emissive] * 3}}
    scene = lambda lights, sky=None, emissive=0.0: {"materials": mat(emissive), "lights": lights, "cameras": [down],
                                                     "sky": sky or {"type": "none"}}
    white = [1, 1, 1]
    at = {"position": [0.0, 1.0, 0.0]}
    lambert = lambda e: ALBEDO / math.pi * e
    s = math.sin(math.radians(30))
    c = math.cos(math.radians(30))
    outer, inner, lm = 40.0, 30.0, 1000.0
    return {
        "calib_emissive": (scene([], emissive=EMISSIVE_CARD), EMISSIVE_CARD),
        "calib_sun": (scene([{"type": "sun", "name": "sun", "direction_to_sun": [s, c, 0], "illuminance_lux": 10000.0,
                              "color": white, "angular_diameter_deg": 0.533}]), lambert(10000 * c)),
        "calib_point": (scene([dict(at, type="point", name="lamp", lumens=lm, color=white, radius=0.0)]), lambert(lm / (4 * math.pi))),
        "calib_spot": (scene([dict(at, type="spot", name="lamp", lumens=lm, color=white, radius=0.0, direction=[0, -1, 0],
                                   inner_deg=inner, outer_deg=outer)]), lambert(spot_candela(lm, inner, outer))),
        "calib_rect": (scene([dict(at, type="rect", name="lamp", lumens=lm, color=white, direction=[0, -1, 0], up=[0, 0, -1],
                                   width=0.5, height=0.5)]),
                       lambert(math.pi * (lm / (math.pi * 0.25)) * rect_irradiance_factor(0.5, 0.5, 1.0))),
        "calib_sky": (scene([], sky={"type": "uniform", "radiance_nits": [1000.0] * 3}), ALBEDO * 1000),
    }
