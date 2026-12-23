"""Minimal deterministic GLB writer: one buffer, triangle meshes, metallic-roughness materials, node TRS."""
import json
import struct
from array import array


def material_json(name, m):
    out = {"name": name, "pbrMetallicRoughness": {
        "baseColorFactor": [*m["base_color"], 1.0], "metallicFactor": m["metallic"],
        "roughnessFactor": m["roughness"]}, "extensions": {}}
    if m["metallic"] == 0:
        # glTF: dielectric F0 = 0.04 * specularFactor. Our "specular" follows Unreal: F0 = 0.08 * specular.
        out["extensions"]["KHR_materials_specular"] = {"specularFactor": m["specular"] / 0.5}
    peak = max(m["emissive_nits"])
    if peak > 0:
        out["emissiveFactor"] = [v / peak for v in m["emissive_nits"]]
        out["extensions"]["KHR_materials_emissive_strength"] = {"emissiveStrength": peak}
    if not out["extensions"]:
        del out["extensions"]
    return out


def write_glb(path, objects, meshes, materials, cameras):
    """objects: [{name, mesh key, translation, rotation(xyzw)}]; meshes: {key: Mesh}."""
    blob = bytearray()
    views, accessors = [], []

    def accessor(data, typecode, comp, kind, count, target, bounds=None):
        raw = array(typecode, data).tobytes()
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(raw), "target": target})
        blob.extend(raw)
        blob.extend(b"\0" * (-len(blob) % 4))
        a = {"bufferView": len(views) - 1, "componentType": comp, "count": count, "type": kind}
        if bounds:
            a["min"], a["max"] = bounds
        accessors.append(a)
        return len(accessors) - 1

    mat_names = sorted({m for o in objects for m in meshes[o["mesh"]]})
    mat_index = {n: i for i, n in enumerate(mat_names)}
    gmeshes, mesh_index = [], {}
    for o in objects:
        key = o["mesh"]
        if key in mesh_index:
            continue
        prims = []
        for mat in sorted(meshes[key]):
            q = meshes[key][mat]
            flat = array("f", [c for p in q.p for c in p])
            lo = [min(flat[i::3]) for i in range(3)]
            hi = [max(flat[i::3]) for i in range(3)]
            n = len(q.p)
            prims.append({"attributes": {
                "POSITION": accessor(flat, "f", 5126, "VEC3", n, 34962, (lo, hi)),
                "NORMAL": accessor([c for p in q.n for c in p], "f", 5126, "VEC3", n, 34962),
                "TEXCOORD_0": accessor([c for p in q.uv for c in p], "f", 5126, "VEC2", n, 34962)},
                "indices": accessor(q.i, "I", 5125, "SCALAR", len(q.i), 34963),
                "material": mat_index[mat]})
        mesh_index[key] = len(gmeshes)
        gmeshes.append({"name": key, "primitives": prims})
    nodes = []
    for o in objects:
        nodes.append({"name": o["name"], "mesh": mesh_index[o["mesh"]],
                      "translation": list(o["translation"]), "rotation": list(o["rotation"])})
    gcams = []
    for c in cameras:
        gcams.append({"type": "perspective", "name": c["name"], "perspective": {
            "yfov": c["vfov_rad"], "znear": 0.01, "aspectRatio": 16 / 9}})
        nodes.append({"name": "camera_" + c["name"], "camera": len(gcams) - 1,
                      "translation": c["position"], "rotation": c["rotation"]})
    mats = [material_json(n, materials[n]) for n in mat_names]
    used = sorted({e for m in mats for e in m.get("extensions", {})})
    doc = {"asset": {"version": "2.0", "generator": "aether benchmarks"}, "scene": 0,
           "scenes": [{"nodes": list(range(len(nodes)))}], "nodes": nodes, "meshes": gmeshes,
           "materials": mats, "accessors": accessors, "bufferViews": views,
           "buffers": [{"byteLength": len(blob)}]}
    if gcams:
        doc["cameras"] = gcams
    if used:
        doc["extensionsUsed"] = used
    text = json.dumps(doc, separators=(",", ":"), sort_keys=True).encode()
    text += b" " * (-len(text) % 4)
    with open(path, "wb") as f:
        f.write(struct.pack("<4sII", b"glTF", 2, 28 + len(text) + len(blob)))
        f.write(struct.pack("<I4s", len(text), b"JSON") + text)
        f.write(struct.pack("<I4s", len(blob), b"BIN\0") + blob)
