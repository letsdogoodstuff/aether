"""Render one benchmark scene with Cycles. Run inside background Blender only:

  Blender --background --factory-startup --python-exit-code 1 --python benchmarks/cycles/render.py -- \
      --scene benchmarks/out/scenes/cornell.json --out x.exr --spp 64 --seed 0

Writes one linear EXR: R G B (nits), depth.Z (planar metres, 1e10 = miss), normal.X/Y/Z (world, glTF axes),
albedo.R/G/B (base colour), plus a .meta.json with the settings. Geometry is imported from the GLB; materials,
lights, sky and camera are rebuilt from the JSON so that their models are explicit (see README).
"""
import argparse
import hashlib
import json
import math
import os
import sys
import tempfile
import time

import bpy
import numpy as np
import OpenImageIO as oiio
from mathutils import Matrix, Vector

LUMA = np.array([0.2126, 0.7152, 0.0722])


def to_b(v):
    """glTF (x, y, z), Y up -> Blender (x, -z, y), Z up: the same mapping as Blender's glTF importer."""
    return Vector((v[0], -v[2], v[1]))


def quat_b(q):
    from mathutils import Quaternion
    return Quaternion((q[3], q[0], -q[2], q[1]))


def parse():
    ap = argparse.ArgumentParser()
    ap.add_argument("--scene", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--camera")
    ap.add_argument("--spp", type=int, default=64)
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--frame", type=int, default=0)
    ap.add_argument("--width", type=int, default=640)
    ap.add_argument("--height", type=int, default=360)
    ap.add_argument("--bounces", type=int, default=32)
    ap.add_argument("--ggx", choices=["single", "multi"], default="single")
    ap.add_argument("--device", choices=["gpu", "cpu"], default="gpu")
    return ap.parse_args(sys.argv[sys.argv.index("--") + 1:])


def build_material(mat, spec, ggx, emission_on):
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    nodes, link = nt.nodes, nt.links.new
    out = nodes.new("ShaderNodeOutputMaterial")
    color = (*spec["base_color"], 1.0)

    def principled(base, metallic):
        p = nodes.new("ShaderNodeBsdfPrincipled")
        p.distribution = "GGX" if ggx == "single" else "MULTI_GGX"
        p.inputs["Base Color"].default_value = base
        p.inputs["Metallic"].default_value = metallic
        p.inputs["Roughness"].default_value = spec["roughness"]
        return p

    def diffuse():
        d = nodes.new("ShaderNodeBsdfDiffuse")
        d.inputs["Color"].default_value = color
        d.inputs["Roughness"].default_value = 0.0
        return d

    if spec["metallic"] >= 1.0:
        surface = principled(color, 1.0).outputs[0]
    elif spec["specular"] > 0:
        # Lambert plus an additive GGX lobe with F0 = 0.08 * specular (the Lambert + GGX split of UE4's
        # published model, Karis 2013). Principled with a black base is the specular lobe alone.
        p = principled((0, 0, 0, 1), 0.0)
        f0 = 0.08 * spec["specular"]
        p.inputs["IOR"].default_value = (1 + math.sqrt(f0)) / (1 - math.sqrt(f0))
        a = nodes.new("ShaderNodeAddShader")
        link(diffuse().outputs[0], a.inputs[0])
        link(p.outputs[0], a.inputs[1])
        surface = a.outputs[0]
    else:
        surface = diffuse().outputs[0]
    peak = max(spec["emissive_nits"])
    if peak > 0 and emission_on:
        e = nodes.new("ShaderNodeEmission")
        e.inputs["Color"].default_value = (*[v / peak for v in spec["emissive_nits"]], 1.0)
        e.inputs["Strength"].default_value = peak
        a = nodes.new("ShaderNodeAddShader")
        link(surface, a.inputs[0])
        link(e.outputs[0], a.inputs[1])
        surface = a.outputs[0]
    link(surface, out.inputs["Surface"])
    for name, value in (("albedo", color), ("roughness", spec["roughness"])):
        aov = nodes.new("ShaderNodeOutputAOV")
        aov.aov_name = name
        if name == "albedo":
            aov.inputs["Color"].default_value = value
        else:
            aov.inputs["Value"].default_value = value


def build_world(doc, base_dir):
    world = bpy.data.worlds.new("sky")
    bpy.context.scene.world = world
    world.use_nodes = True
    nt = world.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputWorld")
    bg = nt.nodes.new("ShaderNodeBackground")
    nt.links.new(bg.outputs[0], out.inputs["Surface"])
    sky = doc["sky"]
    bg.inputs["Strength"].default_value = 1.0
    bg.inputs["Color"].default_value = (0, 0, 0, 1)
    if sky["type"] == "uniform":
        bg.inputs["Color"].default_value = (*sky["radiance_nits"], 1.0)
    elif sky["type"] == "latlong":
        env = nt.nodes.new("ShaderNodeTexEnvironment")
        img = bpy.data.images.load(os.path.join(base_dir, sky["file"]))
        img.colorspace_settings.name = "Linear Rec.709"
        env.image = img
        env.interpolation = "Linear"
        coord = nt.nodes.new("ShaderNodeTexCoord")
        mapping = nt.nodes.new("ShaderNodeMapping")
        mapping.vector_type = "POINT"
        # Our map centre looks along glTF -Z (Blender +Y); Blender's looks along +X.
        mapping.inputs["Rotation"].default_value = (0, 0, math.radians(-90))
        nt.links.new(coord.outputs["Generated"], mapping.inputs["Vector"])
        nt.links.new(mapping.outputs[0], env.inputs["Vector"])
        nt.links.new(env.outputs[0], bg.inputs["Color"])
        world.cycles.sampling_method = "AUTOMATIC"


def add_light(light):
    kind = light["type"]
    data = bpy.data.lights.new(light["name"], {"point": "POINT", "rect": "AREA", "sun": "SUN"}[kind])
    data.color = light["color"]
    obj = bpy.data.objects.new(light["name"], data)
    bpy.context.scene.collection.objects.link(obj)
    if kind == "point":
        data.energy = light["lumens"]  # 1 lm is fed as 1 W, so radiance comes out in nits
        data.shadow_soft_size = 0.0
        obj.location = to_b(light["position"])
    elif kind == "rect":
        data.shape = "RECTANGLE"
        data.size, data.size_y = light["width"], light["height"]
        data.energy = light["lumens"]
        data.spread = math.pi
        d = to_b(light["direction"]).normalized()
        up = to_b(light["up"])
        up = (up - d * up.dot(d)).normalized()
        x = up.cross(-d)
        # A Blender area light emits along its local -Z; local Y is its height.
        obj.matrix_world = Matrix.Translation(to_b(light["position"])) @ Matrix((x, up, -d)).transposed().to_4x4()
        obj.visible_camera = light["camera_visible"]
    else:
        data.energy = light["illuminance_lux"]
        data.angle = math.radians(light["angular_diameter_deg"])
        d = to_b(light["direction_to_sun"])
        obj.rotation_mode = "QUATERNION"
        obj.rotation_quaternion = d.to_track_quat("Z", "Y")
    return obj


def interpolate(keys, frame):
    for a, b in zip(keys, keys[1:]):
        if a["frame"] <= frame <= b["frame"]:
            t = (frame - a["frame"]) / max(1, b["frame"] - a["frame"])
            qa, qb = quat_b(a["rotation"]), quat_b(b["rotation"])
            return to_b([a["translation"][i] * (1 - t) + b["translation"][i] * t for i in range(3)]), qa.slerp(qb, t)
    k = keys[0] if frame < keys[0]["frame"] else keys[-1]
    return to_b(k["translation"]), quat_b(k["rotation"])


def state_at(doc, frame):
    """Light and emissive-material on/off state at a frame."""
    state = {}
    for s in doc["animation"]["lights"]:
        on = True
        for k in s["keys"]:
            if frame >= k["frame"]:
                on = k["on"]
        state[s["name"]] = on
    return state


def setup(args, doc, base_dir):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    bpy.ops.import_scene.gltf(filepath=os.path.join(base_dir, doc["geometry"]))
    for o in [o for o in scene.objects if o.type == "CAMERA"]:
        bpy.data.objects.remove(o)
    state = state_at(doc, args.frame)
    used = {}
    for o in scene.objects:
        for slot in o.material_slots:
            used[slot.material.name] = slot.material
    missing = set(used) - set(doc["materials"])
    if missing:
        raise RuntimeError(f"materials in GLB but not in JSON: {missing}")
    for name, mat in used.items():
        build_material(mat, doc["materials"][name], args.ggx, state.get(name, True))
    for anim in doc["animation"]["objects"]:
        o = scene.objects[anim["node"]]
        o.rotation_mode = "QUATERNION"
        o.location, o.rotation_quaternion = interpolate(anim["keys"], args.frame)
    for light in doc["lights"]:
        if state.get(light["name"], True):
            add_light(light)
    build_world(doc, base_dir)

    cam = next(c for c in doc["cameras"] if c["name"] == (args.camera or doc["cameras"][0]["name"]))
    data = bpy.data.cameras.new("cam")
    data.sensor_fit = "VERTICAL"
    data.angle_y = math.radians(cam["vfov_deg"])
    data.clip_start, data.clip_end = 0.001, 10000.0
    obj = bpy.data.objects.new("cam", data)
    scene.collection.objects.link(obj)
    eye = to_b(cam["position"])
    f = (to_b(cam["target"]) - eye).normalized()
    r = f.cross(to_b(cam["up"])).normalized()
    u = r.cross(f)
    obj.matrix_world = Matrix.Translation(eye) @ Matrix((r, u, -f)).transposed().to_4x4()
    scene.camera = obj

    scene.render.engine = "CYCLES"
    c = scene.cycles
    if args.device == "gpu":
        prefs = bpy.context.preferences.addons["cycles"].preferences  # not saved: factory startup, background
        prefs.compute_device_type = "METAL"
        prefs.get_devices()
        for d in prefs.devices:
            d.use = d.type == "METAL"
        if not any(d.use for d in prefs.devices):
            raise RuntimeError("no Metal device")
        c.device = "GPU"
    else:
        c.device = "CPU"
    c.samples = args.spp
    c.seed = args.seed
    c.use_animated_seed = False
    c.use_adaptive_sampling = False
    c.use_denoising = False
    c.use_guiding = False
    c.max_bounces = c.diffuse_bounces = c.glossy_bounces = c.transmission_bounces = args.bounces
    c.sample_clamp_direct = c.sample_clamp_indirect = 0.0
    c.blur_glossy = 0.0
    c.light_sampling_threshold = 0.0
    c.caustics_reflective = c.caustics_refractive = True
    c.use_fast_gi = False
    c.pixel_filter_type = "BOX"
    c.filter_width = 1.0
    c.film_exposure = 1.0
    r = scene.render
    r.resolution_x, r.resolution_y, r.resolution_percentage = args.width, args.height, 100
    r.dither_intensity = 0.0
    r.film_transparent = False
    r.use_persistent_data = False

    layer = scene.view_layers[0]
    layer.use_pass_z = True
    layer.use_pass_normal = True
    for name, kind in (("albedo", "COLOR"), ("roughness", "VALUE")):
        aov = layer.aovs.add()
        aov.name, aov.type = name, kind
    s = r.image_settings
    if "media_type" in s.bl_rna.properties:
        s.media_type = "MULTI_LAYER_IMAGE"
    s.file_format = "OPEN_EXR_MULTILAYER"
    s.color_depth = "32"
    s.exr_codec = "ZIP"
    return scene


def read_layers(path):
    """All channels of a multilayer EXR (one or many parts), keyed 'Pass.C'."""
    out = {}
    inp = oiio.ImageInput.open(path)
    part = 0
    while inp.seek_subimage(part, 0):
        spec = inp.spec()
        px = inp.read_image(part, 0, 0, spec.nchannels, oiio.FLOAT)
        for i, name in enumerate(spec.channelnames):
            bits = name.split(".")
            key = ".".join(bits[-2:]) if len(bits) > 1 else f"{spec.getattribute('name')}.{name}"
            out[key] = px[..., i]
        part += 1
    inp.close()
    return out


def write_exr(path, channels):
    names = list(channels)
    h, w = channels[names[0]].shape
    spec = oiio.ImageSpec(w, h, len(names), oiio.FLOAT)
    spec.channelnames = tuple(names)
    spec.attribute("compression", "zip")
    out = oiio.ImageOutput.create(path)
    tmp = path + ".tmp.exr"
    if not out.open(tmp, spec):
        raise RuntimeError(out.geterror())
    out.write_image(np.stack([channels[n] for n in names], axis=-1).astype(np.float32))
    out.close()
    os.replace(tmp, path)


def main():
    args = parse()
    with open(args.scene) as f:
        doc = json.load(f)
    base_dir = os.path.dirname(os.path.abspath(args.scene))
    t0 = time.time()
    scene = setup(args, doc, base_dir)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        raw = os.path.join(tmp, "raw.exr")
        scene.render.filepath = raw
        t1 = time.time()
        bpy.ops.render.render(write_still=True)
        t2 = time.time()
        ch = read_layers(raw)

    def pick(layer, comps):
        for c in comps:
            hits = [k for k in ch if k.split(".")[0] == layer and k.split(".")[-1] == c]
            if not hits:
                raise RuntimeError(f"pass {layer}.{c} missing from {sorted(ch)}")
            yield ch[hits[0]]

    rgb = list(pick("Combined", "RGB"))
    nx, ny, nz = pick("Normal", "XYZ")
    z = next(iter(pick("Depth", "Z")))
    albedo = list(pick("albedo", "RGB"))
    write_exr(args.out, {
        "R": rgb[0], "G": rgb[1], "B": rgb[2], "depth.Z": z,
        "normal.X": nx, "normal.Y": nz, "normal.Z": -ny,  # Blender -> glTF axes
        "albedo.R": albedo[0], "albedo.G": albedo[1], "albedo.B": albedo[2]})
    meta = {"scene": doc["name"], "camera": args.camera or doc["cameras"][0]["name"], "frame": args.frame,
            "spp": args.spp, "seed": args.seed, "resolution": [args.width, args.height], "bounces": args.bounces,
            "ggx": args.ggx, "device": args.device, "denoising": False, "clamp": 0, "filter": "box 1px",
            "blender": bpy.app.version_string, "scene_sha256": scene_hash(args.scene, doc),
            "renderer_sha256": hashlib.sha256(open(__file__, "rb").read()).hexdigest(),
            "setup_seconds": round(t1 - t0, 2), "render_seconds": round(t2 - t1, 2)}
    with open(args.out + ".meta.json", "w") as f:
        json.dump(meta, f, indent=1)
    print("RENDERED", json.dumps(meta))


def scene_hash(json_path, doc):
    h = hashlib.sha256()
    files = [json_path, os.path.join(os.path.dirname(json_path), doc["geometry"])]
    if doc["sky"].get("file"):
        files.append(os.path.join(os.path.dirname(json_path), doc["sky"]["file"]))
    for p in files:
        with open(p, "rb") as f:
            h.update(f.read())
    return h.hexdigest()


if __name__ == "__main__":
    main()
