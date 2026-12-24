"""The gate's scenes: written by benchmarks/gen, then reduced to what the engine can show, so that engine, lab and path
tracer are all given the same thing. What had to be changed is returned, with numbers."""
import copy
import json
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
BENCH = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(BENCH, "gen"))

LUMA = (0.2126, 0.7152, 0.0722)
SWITCH_FRAME, SWITCH_FRAMES = 180, 360  # late enough for the light to have spread first


def read_hdr(path):
    """Flat RGBE, as benchmarks/gen writes it."""
    data = open(path, "rb").read()
    head, _, rest = data.partition(b"\n\n")
    line, _, pixels = rest.partition(b"\n")
    _, h, _, w = line.split()
    h, w = int(h), int(w)
    out = []
    for i in range(h * w):
        r, g, b, e = pixels[4 * i:4 * i + 4]
        s = math.ldexp(1.0, e - 136) if e else 0.0
        out.append((r * s, g * s, b * s))
    return w, h, out


def sky_through_window(path, outward=(1.0, 0.0, 0.0)):
    """Mean radiance of the upper sky as a vertical window facing `outward` receives it (cosine weighted). Ground
    geometry hides the lower half."""
    w, h, px = read_hdr(path)
    total, weight = [0.0] * 3, 0.0
    for j in range(h // 2):
        theta = (j + 0.5) / h * math.pi
        for i in range(w):
            phi = ((i + 0.5) / w - 0.5) * 2 * math.pi
            d = (math.sin(theta) * math.sin(phi), math.cos(theta), -math.sin(theta) * math.cos(phi))
            k = max(0.0, sum(a * b for a, b in zip(d, outward))) * math.sin(theta)
            if k > 0:
                weight += k
                for c in range(3):
                    total[c] += k * px[j * w + i][c]
    return [t / weight for t in total]


def reduce_to_engine(doc, sky_path):
    doc = copy.deepcopy(doc)
    changes = []
    sky = doc["sky"]
    if sky["type"] == "latlong":
        mean = sky_through_window(sky_path)
        changes.append({"what": "environment map sky", "why": "the engine shows a uniform sky",
                        "was": {k: sky[k] for k in ("zenith_nits", "horizon_nits", "ground_nits")},
                        "now_uniform_nits": [round(v, 1) for v in mean]})
        doc["sky"] = {"type": "uniform", "radiance_nits": mean}
    matte = sorted(n for n, m in doc["materials"].items() if m["metallic"] < 1 and m["specular"] != 0.5)
    for n in matte:
        doc["materials"][n]["specular"] = 0.5
    if matte:
        changes.append({"what": f"specular 0 of {len(matte)} matte materials",
                        "why": "the engine's dielectrics always reflect 4 % at normal incidence", "now": 0.5})
    return doc, changes


def prepare(name, folder):
    """Writes <folder>/<name>/: the GLB, <name>.gate.json (static), and for the lab <name>.switch.json. Returns paths."""
    import scenes
    out = os.path.join(folder, name)
    scenes.SCENES[name]().write(out)
    source = json.load(open(os.path.join(out, name + ".json")))
    sky_path = os.path.join(out, source["sky"].get("file", ""))
    doc, changes = reduce_to_engine(source, sky_path)
    static = copy.deepcopy(doc)
    static["animation"] = {"fps": 60, "frames": 1, "objects": [], "cameras": [], "lights": []}
    paths = {"glb": os.path.join(out, source["geometry"]), "static": os.path.join(out, name + ".gate.json"),
             "changes": changes}
    write(paths["static"], static)
    if any(l["name"] == "lamp" for l in doc["lights"]):
        switch = copy.deepcopy(static)
        switch["animation"] = {"fps": 60, "frames": SWITCH_FRAMES, "objects": [], "cameras": [], "lights": [
            {"name": "lamp", "keys": [{"frame": 0, "on": True}, {"frame": SWITCH_FRAME, "on": False}]}]}
        paths["switch"] = os.path.join(out, name + ".switch.json")
        write(paths["switch"], switch)
    return paths


def write(path, doc):
    with open(path, "w") as f:
        json.dump(doc, f, indent=1, sort_keys=True)


def light_operations(doc):
    """The JSON's lights and sky as commands. The engine multiplies colour by intensity, without normalising."""
    from scene import _quat_from_basis
    import mesh as M
    ops = []
    for l in doc["lights"]:
        top = max(l["color"])
        color = [c / top for c in l["color"]]
        if l["type"] == "sun":
            d = M.norm(M.mul(l["direction_to_sun"], -1))  # the light travels along -Z of the entity
            r = M.norm(M.cross(d, (0, 1, 0)))
            u = M.cross(r, d)
            comp = {"Transform": {"rotation": _quat_from_basis(r, u, d)},
                    "DirectionalLight": {"lux": l["illuminance_lux"] * top, "color": color,
                                         "angular_diameter": math.radians(l["angular_diameter_deg"]),
                                         "cast_shadows": True}}
        elif l["type"] == "point":
            comp = {"Transform": {"position": l["position"]},
                    "PointLight": {"lumens": l["lumens"] * top, "color": color, "range": 1000, "source_radius": l["radius"],
                                   "cast_shadows": True}}
        else:
            raise ValueError("the gate scenes have no " + l["type"] + " lights")
        ops.append({"op": "create", "path": "/light_" + l["name"], "set": comp})
    if doc["sky"]["type"] == "none":
        return ops
    c = doc["sky"]["radiance_nits"]
    # SkyLight.nits above 0 is a uniform sky of that luminance in place of the computed one, so the sun's lux is what
    # reaches the surfaces.
    ops.append({"op": "create", "path": "/sky", "set": {"SkyLight": {
        "intensity": 1, "nits": max(c), "color": [v / max(c) for v in c], "environment": "", "yaw": 0}}})
    return ops
