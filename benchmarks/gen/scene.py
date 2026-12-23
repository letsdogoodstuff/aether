"""Scene container, sidecar JSON, sky maps, camera projection and overlap checks."""
import json
import math
import os

import gltf
import mesh as M

LUMA = (0.2126, 0.7152, 0.0722)


def unit_color(c):
    """Scale a linear colour so its Rec.709 luminance is 1: light quantities stay truly photometric."""
    y = sum(a * b for a, b in zip(c, LUMA))
    return [v / y for v in c]


def quat_y(deg):
    h = math.radians(deg) / 2
    return (0.0, math.sin(h), 0.0, math.cos(h))


def rotate(q, v):
    x, y, z, w = q
    t = M.mul(M.cross((x, y, z), v), 2)
    return M.add(M.add(v, M.mul(t, w)), M.cross((x, y, z), t))


def camera_basis(cam):
    f = M.norm(M.sub(cam["target"], cam["position"]))
    r = M.norm(M.cross(f, cam["up"]))
    return r, M.cross(r, f), f


def _quat_from_basis(r, u, f):
    m = [[r[0], u[0], -f[0]], [r[1], u[1], -f[1]], [r[2], u[2], -f[2]]]
    t = m[0][0] + m[1][1] + m[2][2]
    if t > 0:
        s = math.sqrt(t + 1) * 2
        return [(m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s, s / 4]
    i = max(range(3), key=lambda k: m[k][k])
    j, k = (i + 1) % 3, (i + 2) % 3
    s = math.sqrt(1 + m[i][i] - m[j][j] - m[k][k]) * 2
    q = [0, 0, 0, (m[k][j] - m[j][k]) / s]
    q[i], q[j], q[k] = s / 4, (m[j][i] + m[i][j]) / s, (m[k][i] + m[i][k]) / s
    return q


def project(cam, p, aspect=16 / 9):
    """World point -> (u, v) in [0,1] image coordinates, origin top left. None if behind the camera."""
    r, u, f = camera_basis(cam)
    d = M.sub(p, cam["position"])
    z = M.dot(d, f)
    if z <= 1e-6:
        return None
    t = math.tan(math.radians(cam["vfov_deg"]) / 2)
    return (0.5 + M.dot(d, r) / (z * t * aspect) / 2, 0.5 - M.dot(d, u) / (z * t) / 2)


def _bounds(boxes):
    lo, hi = [1e30] * 3, [-1e30] * 3
    for c, h, yaw in boxes:
        ca, sa = abs(math.cos(yaw)), abs(math.sin(yaw))
        e = (ca * h[0] + sa * h[2], h[1], sa * h[0] + ca * h[2])
        for i in range(3):
            lo[i], hi[i] = min(lo[i], c[i] - e[i]), max(hi[i], c[i] + e[i])
    return lo, hi


def _aabb(a, b, tol):
    return all(min(a[1][k], b[1][k]) - max(a[0][k], b[0][k]) > tol for k in range(3))


def _obb(a, b, tol):
    """Overlap of two boxes rotated about Y: separating axis test in the XZ plane plus the Y interval."""
    (ca, ha, ya), (cb, hb, yb) = a, b
    if ha[1] + hb[1] - abs(ca[1] - cb[1]) <= tol:
        return False
    d = (ca[0] - cb[0], ca[2] - cb[2])
    axes = [(math.cos(y + k), -math.sin(y + k)) for y in (ya, yb) for k in (0, math.pi / 2)]
    for ax in axes:
        reach = 0.0
        for h, y in ((ha, ya), (hb, yb)):
            reach += h[0] * abs(ax[0] * math.cos(y) - ax[1] * math.sin(y))
            reach += h[2] * abs(ax[0] * math.sin(y) + ax[1] * math.cos(y))
        if reach - abs(ax[0] * d[0] + ax[1] * d[1]) <= tol:
            return False
    return True


class Scene:
    def __init__(self, name, description):
        self.name, self.description = name, description
        self.materials, self.meshes, self.objects = {}, {}, []
        self.lights, self.cameras, self.regions = [], [], []
        self.sky = {"type": "none"}
        self.ev100 = 7.0
        self.animation = {"fps": 60, "frames": 1, "objects": [], "cameras": [], "lights": []}
        self.notes = []
        self.allow_overlap = set()

    def material(self, name, color, roughness=1.0, metallic=0.0, specular=0.0, emissive=None):
        self.materials[name] = {"base_color": [float(c) for c in color], "roughness": float(roughness),
                                "metallic": float(metallic), "specular": float(specular),
                                "emissive_nits": [float(v) for v in (emissive or (0, 0, 0))]}
        return name

    def add(self, name, mesh, pos=(0, 0, 0), yaw=0.0, key=None, group=None, solid=True):
        """key shares one mesh between instances. group names objects allowed to interpenetrate."""
        assert name not in {o["name"] for o in self.objects}, name
        key = key or name
        if key not in self.meshes:
            M.check(mesh, f"{self.name}/{key}")
            self.meshes[key] = mesh
        self.objects.append({"name": name, "mesh": key, "translation": [float(v) for v in pos],
                             "rotation": list(quat_y(yaw)), "group": group, "solid": solid})

    def camera(self, name, position, target, vfov_deg, up=(0, 1, 0), ev100=None):
        c = {"name": name, "position": list(map(float, position)), "target": list(map(float, target)),
             "up": list(up), "vfov_deg": float(vfov_deg)}
        if ev100 is not None:
            c["ev100"] = ev100
        self.cameras.append(c)

    def rect_light(self, name, position, direction, up, width, height, lumens, color=(1, 1, 1)):
        area = width * height
        self.lights.append({"type": "rect", "name": name, "position": list(position), "direction": list(direction),
                            "up": list(up), "width": width, "height": height, "lumens": lumens,
                            "luminance_nits": lumens / (math.pi * area), "color": unit_color(color),
                            "two_sided": False, "camera_visible": False})

    def point_light(self, name, position, lumens, color=(1, 1, 1)):
        self.lights.append({"type": "point", "name": name, "position": list(position), "lumens": lumens,
                            "candela": lumens / (4 * math.pi), "color": unit_color(color), "radius": 0.0})

    def sun(self, toward, lux, color=(1.0, 0.95, 0.88), angle=0.533):
        self.lights.append({"type": "sun", "name": "sun", "direction_to_sun": list(M.norm(toward)),
                            "illuminance_lux": lux, "color": unit_color(color), "angular_diameter_deg": angle})

    def region(self, name, corners, camera=None, shrink=0.12, note=None):
        """Measurement region: a world-space patch projected into the camera as a polygon."""
        cam = next(c for c in self.cameras if c["name"] == (camera or self.cameras[0]["name"]))
        centre = [sum(c[i] for c in corners) / len(corners) for i in range(3)]
        poly = [project(cam, [c[i] + (centre[i] - c[i]) * shrink for i in range(3)]) for c in corners]
        if any(p is None or not (-0.001 <= p[0] <= 1.001 and -0.001 <= p[1] <= 1.001) for p in poly):
            print(f"BAD {self.name}: region {name} is outside camera {cam['name']}: {poly}")
        r = {"name": name, "camera": cam["name"], "polygon": [[round(a, 5), round(b, 5)] for a, b in poly]}
        if note:
            r["note"] = note
        self.regions.append(r)

    def animate(self, node, keys, frames):
        """keys: [(frame, translation[, yaw_deg])], linear between keys."""
        self.animation["frames"] = max(self.animation["frames"], frames)
        self.animation["objects"].append({"node": node, "keys": [
            {"frame": k[0], "translation": list(k[1]), "rotation": list(quat_y(k[2] if len(k) > 2 else 0))}
            for k in keys]})

    def switch_light(self, name, keys, frames):
        """name: a light or an emissive material; keys: [(frame, on)], step changes."""
        self.animation["frames"] = max(self.animation["frames"], frames)
        self.animation["lights"].append({"name": name, "keys": [{"frame": f, "on": on} for f, on in keys]})

    def oriented_boxes(self, o, offset=(0, 0, 0)):
        """World boxes of the object's solid parts as (centre, half extents, yaw)."""
        q = o["rotation"]
        yaw = 2 * math.atan2(q[1], q[3])
        out = []
        for lo, hi in self.meshes[o["mesh"]].solids():
            c = M.add(M.add(rotate(q, [(a + b) / 2 for a, b in zip(lo, hi)]), o["translation"]), offset)
            out.append((c, [(b - a) / 2 for a, b in zip(lo, hi)], yaw))
        return out

    def translation_at(self, name, frame):
        keys = next(a["keys"] for a in self.animation["objects"] if a["node"] == name)
        for a, b in zip(keys, keys[1:]):
            if a["frame"] <= frame <= b["frame"]:
                t = (frame - a["frame"]) / max(1, b["frame"] - a["frame"])
                return [a["translation"][i] * (1 - t) + b["translation"][i] * t for i in range(3)]
        return (keys[0] if frame < keys[0]["frame"] else keys[-1])["translation"]

    def check_overlaps(self, tol=0.0005):
        """Separate solid objects must not interpenetrate (touching is fine), in any animation frame."""
        solids = [o for o in self.objects if o["solid"]]
        boxes = {o["name"]: self.oriented_boxes(o) for o in solids}
        bounds = lambda bs: _bounds(bs)
        ext = {n: bounds(b) for n, b in boxes.items()}

        def hit(a, b, ea, eb):
            if not _aabb(ea, eb, tol):
                return False
            return any(_obb(x, y, tol) for x in a for y in b)

        def related(a, b):
            return a["group"] and a["group"] == b["group"]

        bad = []
        for i, a in enumerate(solids):
            for b in solids[i + 1:]:
                if not related(a, b) and hit(boxes[a["name"]], boxes[b["name"]], ext[a["name"]], ext[b["name"]]):
                    bad.append((a["name"], b["name"]))
        moving = {a["node"] for a in self.animation["objects"]}
        for frame in range(0, self.animation["frames"], 2 if moving else 10 ** 9):
            now = {}
            for o in solids:
                if o["name"] in moving:
                    d = M.sub(self.translation_at(o["name"], frame), o["translation"])
                    b = self.oriented_boxes(o, d)
                    now[o["name"]] = (b, _bounds(b))
                else:
                    now[o["name"]] = (boxes[o["name"]], ext[o["name"]])
            for a in solids:
                if a["name"] not in moving:
                    continue
                for b in solids:
                    if b is not a and not related(a, b) and hit(now[a["name"]][0], now[b["name"]][0],
                                                                now[a["name"]][1], now[b["name"]][1]):
                        bad.append((a["name"], b["name"], frame))
        if bad:
            raise ValueError(f"{self.name}: overlapping objects: {bad[:12]} ({len(bad)} pairs)")

    def write(self, out_dir):
        self.check_overlaps()
        os.makedirs(out_dir, exist_ok=True)
        cams = []
        for c in self.cameras:
            r, u, f = camera_basis(c)
            cams.append({"name": c["name"], "position": c["position"], "rotation": _quat_from_basis(r, u, f),
                         "vfov_rad": math.radians(c["vfov_deg"])})
        gltf.write_glb(os.path.join(out_dir, self.name + ".glb"), self.objects, self.meshes, self.materials, cams)
        used = sorted({m for o in self.objects for m in self.meshes[o["mesh"]]})
        for c in self.cameras:  # every camera states the exposure its images are compared at
            c.setdefault("ev100", self.ev100)
            c["exposure_multiplier"] = 1.0 / (1.2 * 2 ** c["ev100"])
        sky = dict(self.sky)
        pixels = sky.pop("pixels", None)
        if pixels:
            write_hdr(os.path.join(out_dir, sky["file"]), sky["width"], sky["height"], pixels)
        unique = sum(m.triangles() for m in self.meshes.values())
        total = sum(self.meshes[o["mesh"]].triangles() for o in self.objects)
        doc = {
            "schema": 1, "name": self.name, "description": self.description, "geometry": self.name + ".glb",
            "units": {"length": "m", "up": "+Y", "handedness": "right", "forward": "-Z", "color": "linear Rec.709",
                      "radiance": "cd/m2 (nits)"},
            "resolution": [640, 360],
            "materials": {n: self.materials[n] for n in used},
            "lights": self.lights, "sky": sky, "cameras": self.cameras, "regions": self.regions,
            "animation": self.animation, "notes": self.notes,
            "statistics": {"objects": len(self.objects), "unique_triangles": unique, "instanced_triangles": total},
        }
        with open(os.path.join(out_dir, self.name + ".json"), "w") as f:
            json.dump(doc, f, indent=1, sort_keys=True)
            f.write("\n")
        return doc


def write_hdr(path, w, h, pixels):
    """Radiance RGBE, flat (not run-length encoded), row 0 is the zenith."""
    out = bytearray(b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n" + f"-Y {h} +X {w}\n".encode())
    for r, g, b in pixels:
        m = max(r, g, b)
        if m < 1e-32:
            out += b"\0\0\0\0"
            continue
        frac, exp = math.frexp(m)
        s = frac * 256 / m
        out += bytes((min(255, int(r * s + 0.5)), min(255, int(g * s + 0.5)), min(255, int(b * s + 0.5)), exp + 128))
    with open(path, "wb") as f:
        f.write(out)


def latlong_direction(u, v):
    """Sky map convention: u = 0.5 + atan2(x, -z) / 2pi, v = acos(y) / pi. Image centre looks along -Z."""
    phi, theta = (u - 0.5) * 2 * math.pi, v * math.pi
    return (math.sin(theta) * math.sin(phi), math.cos(theta), -math.sin(theta) * math.cos(phi))


def gradient_sky(name, zenith, horizon, ground, width=256, height=128):
    """Azimuthally symmetric daylight sky. Colours are linear RGB radiance in nits."""
    pixels = []
    for j in range(height):
        y = latlong_direction(0.5, (j + 0.5) / height)[1]
        if y >= 0:
            t = (1 - y) ** 3
            c = tuple(zenith[i] * (1 - t) + horizon[i] * t for i in range(3))
        else:
            c = ground
        pixels += [c] * width
    return {"type": "latlong", "file": name, "width": width, "height": height, "pixels": pixels,
            "zenith_nits": list(zenith), "horizon_nits": list(horizon), "ground_nits": list(ground)}
