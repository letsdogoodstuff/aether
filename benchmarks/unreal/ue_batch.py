"""Runs inside the Unreal editor (started by run.py with -ExecCmds="py <this file>"): builds the levels from the same
files Aether reads, captures the buffers of the scene check and renders with Movie Render Queue. Everything that is done
is recorded at once, so a new start goes on where the last one stopped. AETHER_UE_JOB names the job file.

Written against the public Python API documentation; not yet run in an editor, so each step reports its own failure and
the others go on."""
import json
import math
import os
import sys
import time
import traceback
from array import array

import unreal

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.dont_write_bytecode = True
import common as C  # noqa: E402

JOB = C.read_json(os.environ["AETHER_UE_JOB"])
STATE_PATH = JOB["state"]
STATE = C.read_json(STATE_PATH) if os.path.exists(STATE_PATH) else {"done": {}, "failed": {}, "facts": {}}

assets = unreal.EditorAssetLibrary
tools = unreal.AssetToolsHelpers.get_asset_tools()
materials_lib = unreal.MaterialEditingLibrary


def log(text):
    unreal.log("AETHER " + text)
    with open(JOB["log"], "a") as f:
        f.write(time.strftime("%H:%M:%S ") + text + "\n")


def done(key, value=True):
    STATE["done"][key] = value
    STATE["failed"].pop(key, None)
    C.write_json(STATE_PATH, STATE)


def failed(key, error):
    STATE["failed"][key] = error[-3000:]
    C.write_json(STATE_PATH, STATE)
    log("FAILED " + key + ": " + error.strip().splitlines()[-1])


def fact(key, value):
    STATE["facts"][key] = value
    C.write_json(STATE_PATH, STATE)


def world():
    return unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()


def levels():
    return unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)


def spawn(cls, label, location=(0, 0, 0), rotation=None):
    actor = unreal.get_editor_subsystem(unreal.EditorActorSubsystem).spawn_actor_from_class(
        cls, unreal.Vector(*location), rotation or unreal.Rotator())
    actor.set_actor_label(label)
    return actor


def actor_by_label(label):
    for actor in unreal.get_editor_subsystem(unreal.EditorActorSubsystem).get_all_level_actors():
        if actor.get_actor_label() == label:
            return actor
    raise RuntimeError("no actor " + label + " in the level")


def colour(c):
    return unreal.LinearColor(c[0], c[1], c[2], 1.0)


def make_asset(name, folder, cls, factory):
    path = folder + "/" + name
    if assets.does_asset_exist(path):
        assets.delete_asset(path)
    asset = tools.create_asset(name, folder, cls, factory)
    if asset is None:
        raise RuntimeError("could not create " + path)
    return asset


# ---------------------------------------------------------------- materials

def parent_material(name, textured, sky=False):
    """One material with parameters: what the file's materials say, and nothing else."""
    path = "/Game/Mat/" + name
    if assets.does_asset_exist(path):
        return assets.load_asset(path)
    m = make_asset(name, "/Game/Mat", unreal.Material, unreal.MaterialFactoryNew())
    node = lambda cls, y, x=-500: materials_lib.create_material_expression(m, cls, x, y)

    def scalar(param, value, y):
        e = node(unreal.MaterialExpressionScalarParameter, y)
        e.set_editor_property("parameter_name", param)
        e.set_editor_property("default_value", value)
        return e

    def vector(param, value, y):
        e = node(unreal.MaterialExpressionVectorParameter, y)
        e.set_editor_property("parameter_name", param)
        e.set_editor_property("default_value", colour(value))
        return e

    def sample(param, default, kind, y):
        e = node(unreal.MaterialExpressionTextureSampleParameter2D, y, -900)
        e.set_editor_property("parameter_name", param)
        e.set_editor_property("texture", assets.load_asset(default))
        e.set_editor_property("sampler_type", kind)
        return e

    def times(a, a_out, b, b_out, y):
        e = node(unreal.MaterialExpressionMultiply, y, -250)
        materials_lib.connect_material_expressions(a, a_out, e, "A")
        materials_lib.connect_material_expressions(b, b_out, e, "B")
        return e

    P = unreal.MaterialProperty
    emissive = vector("Emissive", (0, 0, 0), 600)
    if sky:
        m.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_UNLIT)
        m.set_editor_property("two_sided", True)
        m.set_editor_property("is_sky", True)
        materials_lib.connect_material_property(emissive, "", P.MP_EMISSIVE_COLOR)
    else:
        base = vector("BaseColor", (0.5, 0.5, 0.5), 0)
        rough, metal, spec = scalar("Roughness", 1.0, 200), scalar("Metallic", 0.0, 300), scalar("Specular", 0.5, 400)
        outputs = {P.MP_BASE_COLOR: (base, ""), P.MP_ROUGHNESS: (rough, ""), P.MP_METALLIC: (metal, ""),
                   P.MP_SPECULAR: (spec, ""), P.MP_EMISSIVE_COLOR: (emissive, "")}
        if textured:
            white = "/Engine/EngineResources/WhiteSquareTexture"
            colour_kind = unreal.MaterialSamplerType.SAMPLERTYPE_COLOR
            linear = unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR
            t_base = sample("BaseColorMap", white, colour_kind, -100)
            t_mr = sample("MetallicRoughnessMap", "/Game/Mat/T_White_Linear", linear, 200)
            t_emit = sample("EmissiveMap", white, colour_kind, 700)
            t_normal = sample("NormalMap", "/Engine/EngineMaterials/DefaultNormal",
                              unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL, 900)
            outputs[P.MP_BASE_COLOR] = (times(base, "", t_base, "RGB", -50), "")
            outputs[P.MP_ROUGHNESS] = (times(rough, "", t_mr, "G", 200), "")
            outputs[P.MP_METALLIC] = (times(metal, "", t_mr, "B", 300), "")
            outputs[P.MP_EMISSIVE_COLOR] = (times(emissive, "", t_emit, "RGB", 650), "")
            outputs[P.MP_NORMAL] = (t_normal, "RGB")
        for prop, (expression, output) in outputs.items():
            materials_lib.connect_material_property(expression, output, prop)
    materials_lib.recompile_material(m)
    assets.save_asset(path)
    return m


def import_file(path, folder):
    task = unreal.AssetImportTask()
    for key, value in (("filename", path), ("destination_path", folder), ("automated", True), ("save", True), ("replace_existing", True)):
        task.set_editor_property(key, value)
    tools.import_asset_tasks([task])
    return [a.split(".")[0] for a in assets.list_assets(folder, recursive=True)]


def texture(level, file, srgb, normal):
    name = os.path.splitext(os.path.basename(file))[0]
    folder = "/Game/Textures/" + level
    existing = [a for a in assets.list_assets(folder, recursive=True) if a.split(".")[0].endswith("/" + name)] if assets.does_directory_exist(folder) else []
    path = existing[0].split(".")[0] if existing else next(a for a in import_file(file, folder) if a.endswith("/" + name))
    t = assets.load_asset(path)
    t.set_editor_property("srgb", srgb)
    if normal:
        t.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_NORMALMAP)
        t.set_editor_property("flip_green_channel", True)  # glTF: green up; Unreal: green down
    elif not srgb:
        t.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
    assets.save_asset(path)
    return t


def instance(level, name, values, textures_from):
    textured = bool(values.get("textures"))
    mi = make_asset("MI_" + name, "/Game/Mat/" + level, unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew())
    materials_lib.set_material_instance_parent(mi, parent_material("M_Textured" if textured else "M_Plain", textured))
    emit = values.get("emissive_nits", [0, 0, 0])
    emit = emit if isinstance(emit, list) else [emit] * 3
    materials_lib.set_material_instance_vector_parameter_value(mi, "BaseColor", colour(values["base_color"]))
    materials_lib.set_material_instance_vector_parameter_value(mi, "Emissive", colour(emit))
    for param, key, otherwise in (("Roughness", "roughness", 1.0), ("Metallic", "metallic", 0.0), ("Specular", "specular", 0.5)):
        materials_lib.set_material_instance_scalar_parameter_value(mi, param, float(values.get(key, otherwise)))
    slots = {"base_color": ("BaseColorMap", True, False), "metallic_roughness": ("MetallicRoughnessMap", False, False),
             "emissive": ("EmissiveMap", True, False), "normal": ("NormalMap", False, True)}
    for key, file in (values.get("textures") or {}).items():
        if key in slots and file:
            param, srgb, normal = slots[key]
            materials_lib.set_material_instance_texture_parameter_value(mi, param, texture(level, os.path.join(textures_from, file), srgb, normal))
    assets.save_asset("/Game/Mat/" + level + "/MI_" + name)
    return mi


# ---------------------------------------------------------------- levels

def import_scene(level):
    """Meshes and their materials, once per scene: every level of the scene shows the same assets. Returns (mapping,
    {node: mesh})."""
    name = level["scene"]
    doc = C.read_json(level["doc"])
    linear_white = "/Game/Mat/T_White_Linear"
    if not assets.does_asset_exist(linear_white):
        assets.duplicate_asset("/Engine/EngineResources/WhiteSquareTexture", linear_white)
        t = assets.load_asset(linear_white)
        t.set_editor_property("srgb", False)
        assets.save_asset(linear_white)
    known = STATE["facts"].get(name + " meshes")
    if known:
        return known["mapping"], {node: assets.load_asset(path) for node, path in known["paths"].items()}
    folder = "/Game/Meshes/" + name
    if assets.does_directory_exist(folder):
        assets.delete_directory(folder)
    started = time.time()
    meshes = {}
    for path in import_file(level["glb"], folder):
        asset = assets.load_asset(path)
        if isinstance(asset, unreal.StaticMesh):
            meshes[path.rsplit("/", 1)[1]] = asset
    fact(name + " import", {"seconds": round(time.time() - started, 1), "static meshes": len(meshes), "nodes": len(level["bounds"])})
    # The importer may prefix or suffix names; match each node to one mesh.
    by_node = {}
    for node in level["bounds"]:
        exact = [k for k in meshes if k == node] or [k for k in meshes if k.endswith("_" + node) or k.startswith(node + "_")]
        if len(exact) == 1:
            by_node[node] = meshes[exact[0]]
    if len(by_node) != len(level["bounds"]):
        raise RuntimeError(f"{len(by_node)} of {len(level['bounds'])} nodes found among the imported meshes: {sorted(meshes)[:20]}")
    found = {}
    for node, mesh in by_node.items():
        box = mesh.get_bounding_box()
        found[node] = ([box.min.x, box.min.y, box.min.z], [box.max.x, box.max.y, box.max.z])
    mapping, worst = C.which_mapping(found, level["bounds"])
    fact(name + " axis mapping", {"chosen": mapping, "worst_error_cm": worst})
    if mapping is None:
        raise RuntimeError("the imported meshes fit no axis mapping: " + json.dumps(worst))

    nanite_was = 0
    mesh_tools = unreal.get_editor_subsystem(unreal.StaticMeshEditorSubsystem)
    instances = {}
    casts = doc.get("objects", {})
    for node, mesh in by_node.items():
        try:
            nanite = mesh_tools.get_nanite_settings(mesh)
        except AttributeError:
            nanite = mesh.get_editor_property("nanite_settings")
        if nanite.enabled:
            nanite_was += 1
            nanite.enabled = False
            mesh_tools.set_nanite_settings(mesh, nanite, True)
        for i, slot in enumerate(mesh.get_editor_property("static_materials")):
            wanted = str(slot.get_editor_property("imported_material_slot_name"))
            match = wanted if wanted in doc["materials"] else str(slot.get_editor_property("material_slot_name"))
            if match not in doc["materials"]:
                raise RuntimeError(f"mesh {node}: slot {wanted} names no material of the file")
            if match not in instances:
                instances[match] = instance(name, match, doc["materials"][match], os.path.dirname(level["doc"]))
            mesh.set_material(i, instances[match])
        assets.save_loaded_asset(mesh)
    fact(name + " nanite", {"meshes the import made Nanite, then switched off": nanite_was})
    fact(name + " meshes", {"mapping": mapping, "paths": {node: mesh.get_path_name().split(".")[0] for node, mesh in by_node.items()}})
    return mapping, by_node


def floor_top(actors):
    """The height (cm) of the upper face of the template's floor."""
    try:
        meshes = [a for a in actors if a.get_class().get_name() == "StaticMeshActor" and "sky" not in str(a.get_actor_label()).lower()]
        named = [a for a in meshes if "floor" in str(a.get_actor_label()).lower()]
        floor = max(named or meshes, key=lambda a: a.get_actor_bounds(False)[1].x)
        origin, extent = floor.get_actor_bounds(False)
        top = float(origin.z + extent.z)
        fact("template floor", {"actor": str(floor.get_actor_label()), "top_cm": top})
        return top
    except Exception as error:
        fact("template floor", "not found, objects stay at height 0: " + str(error))
        return 0.0


def spawn_meshes(doc, by_node, leave_out=(), height=0.0):
    casts = doc.get("objects", {})
    for node, mesh in by_node.items():
        if node in leave_out:
            continue
        actor = spawn(unreal.StaticMeshActor, node, (0, 0, height))
        component = actor.static_mesh_component
        component.set_static_mesh(mesh)
        if casts.get(node, {}).get("cast_shadows") is False:
            component.set_editor_property("cast_shadow", False)


def above_air(doc):
    """Factor on the sun's lux: Aether's are at the ground under a sun overhead, Unreal's above the air. 1 / luminance of
    the light that Aether's air lets through from there (0.8633, 0.8183, 0.7116). A scene without an atmosphere has no air."""
    return 1.2192 if doc.get("sky", {}).get("type") == "atmosphere" else 1.0


def add_lights(doc, mapping, kinds=("sun", "point", "spot", "rect")):
    sky = doc.get("sky", {"type": "none"})
    place = lambda p: C.to_ue(mapping, p)
    towards = lambda d: unreal.MathLibrary.make_rot_from_x(unreal.Vector(*C.to_ue(mapping, d, 1.0)))
    for light in [l for l in doc["lights"] if l["type"] in kinds]:
        label = "light_" + light["name"]
        color, top = C.split_color(light.get("color", [1, 1, 1]))
        kind = light["type"]
        if kind == "sun":
            actor = spawn(unreal.DirectionalLight, label, rotation=towards([-v for v in light["direction_to_sun"]]))
        else:
            cls = {"point": unreal.PointLight, "spot": unreal.SpotLight, "rect": unreal.RectLight}[kind]
            aim = light.get("direction")
            rotation = None
            if kind == "rect":
                up = light.get("up", [0, 1, 0])
                rotation = unreal.MathLibrary.make_rot_from_xz(unreal.Vector(*C.to_ue(mapping, aim, 1.0)), unreal.Vector(*C.to_ue(mapping, up, 1.0)))
            elif aim:
                rotation = towards(aim)
            actor = spawn(cls, label, place(light["position"]), rotation)
        comp = actor.get_component_by_class(unreal.LightComponent)
        comp.set_mobility(unreal.ComponentMobility.MOVABLE)
        comp.set_light_color(colour(color), True)
        fact("light colour " + str([round(float(v), 3) for v in color]), str(comp.get_editor_property("light_color")))  # sRGB-encoded
        if kind == "sun":
            comp.set_editor_property("intensity", float(light["illuminance_lux"] * top * above_air(doc)))
            comp.set_editor_property("light_source_angle", float(light.get("angular_diameter_deg", 0.533)))
            comp.set_editor_property("atmosphere_sun_light", sky["type"] == "atmosphere")
        else:
            comp.set_editor_property("attenuation_radius", float(light.get("range", 100.0)) * 100)
            if kind == "spot":
                comp.set_editor_property("intensity_units", unreal.LightUnits.CANDELAS)
                comp.set_editor_property("intensity", float(C.spot_candela(light["lumens"], light["inner_deg"], light["outer_deg"]) * top))
                comp.set_editor_property("inner_cone_angle", float(light["inner_deg"]))
                comp.set_editor_property("outer_cone_angle", float(light["outer_deg"]))
            else:
                comp.set_editor_property("intensity_units", unreal.LightUnits.LUMENS)
                comp.set_editor_property("intensity", float(light["lumens"] * top))
            if kind == "rect":
                comp.set_editor_property("source_width", float(light["width"]) * 100)
                comp.set_editor_property("source_height", float(light["height"]) * 100)
                comp.set_editor_property("barn_door_length", 0.0)
                comp.set_editor_property("barn_door_angle", 90.0)
                if "candela" in light:  # rect_test.py
                    comp.set_editor_property("intensity_units", unreal.LightUnits.CANDELAS)
                    comp.set_editor_property("intensity", float(light["candela"] * top))
            else:
                comp.set_editor_property("source_radius", float(light.get("radius", 0.0)) * 100)


def add_sky(name, doc):
    sky = doc.get("sky", {"type": "none"})
    if sky["type"] != "none":
        if sky["type"] == "atmosphere":
            spawn(unreal.SkyAtmosphere, "atmosphere")
        elif sky["type"] == "uniform":
            dome = spawn(unreal.StaticMeshActor, "sky_dome")
            component = dome.static_mesh_component
            component.set_static_mesh(assets.load_asset("/Engine/BasicShapes/Sphere"))
            dome.set_actor_scale3d(unreal.Vector(4000, 4000, 4000))  # 2 km radius
            component.set_editor_property("cast_shadow", False)
            mi = make_asset("MI_sky_" + name, "/Game/Mat/" + name, unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew())
            materials_lib.set_material_instance_parent(mi, parent_material("M_Sky", False, sky=True))
            materials_lib.set_material_instance_vector_parameter_value(mi, "Emissive", colour(sky["radiance_nits"]))
            assets.save_asset("/Game/Mat/" + name + "/MI_sky_" + name)  # or the level finds none when it is loaded again: black
            component.set_material(0, mi)
        else:
            raise RuntimeError("no rule for a sky of type " + sky["type"])
        skylight = spawn(unreal.SkyLight, "skylight")
        comp = skylight.get_component_by_class(unreal.SkyLightComponent)
        comp.set_mobility(unreal.ComponentMobility.MOVABLE)
        comp.set_editor_property("real_time_capture", True)
        comp.set_editor_property("intensity", float(sky.get("intensity", 1.0)))
        comp.set_editor_property("lower_hemisphere_is_black", False)


def new_level(name, template=None):
    """An empty level, or a copy of the template. The editor refuses a path that exists, and leaves the old level open."""
    path = "/Game/Maps/" + name
    if assets.does_asset_exist(path):
        levels().load_level("/Engine/Maps/Entry")
        assets.delete_asset(path)
    made = levels().new_level_from_template(path, template) if template else levels().new_level(path)
    if not made:
        raise RuntimeError("the editor did not make the level " + path)


def basic_level():
    """The editor's own Basic template."""
    found = [a.split(".")[0] for a in assets.list_assets("/Engine/Maps/Templates", recursive=False)]
    template = next((a for a in found if a.endswith("Template_Default")), None) or next((a for a in found if "Default" in a or "Basic" in a), None)
    fact("level templates", found)
    if template is None:
        raise RuntimeError("no Basic level among " + str(found))
    return template


class WrongLevel(Exception):
    """A level holds something else than it should. This ends the batch: its pictures would look right and be wrong."""


def keep_fog_only(name):
    """Of a copy of the template: its height fog as it is, values and place. Everything else goes."""
    editor = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
    is_fog = lambda actor: actor.get_class().get_name() == "ExponentialHeightFog"
    called = lambda actor: f"{actor.get_actor_label()} ({actor.get_class().get_name()})"
    for actor in [a for a in editor.get_all_level_actors() if not is_fog(a)]:
        label = called(actor)
        try:
            why = "" if editor.destroy_actor(actor) else "destroy_actor said no"
        except Exception as error:
            why = str(error)
        if why:
            raise WrongLevel(f"{name}: the editor kept {label} of its Basic level: {why}")
    left = list(editor.get_all_level_actors())  # what it says is one thing, what is there another
    fogs = [a for a in left if is_fog(a)]
    if len(fogs) != 1 or len(left) != 1:
        raise WrongLevel(f"{name}: one height fog should be left of the Basic level, there is: {', '.join(called(a) for a in left) or 'nothing'}")
    component = fogs[0].get_component_by_class(unreal.ExponentialHeightFogComponent)
    fact(name + " haze", {"height_cm": float(fogs[0].get_actor_location().z),
                          **{k: str(component.get_editor_property(k)) for k in ("fog_density", "fog_height_falloff", "start_distance", "fog_max_opacity")}})


def build_level(level):
    """The level for the numbers: what the file says, on nothing. Under a computed sky also the height fog that the editor's
    Basic level has, as ours has such a haze by default; no clouds."""
    name = level["name"]
    doc = C.read_json(level["doc"])
    mapping, by_node = import_scene(level)
    if doc.get("sky", {}).get("type") == "atmosphere":
        new_level(name, basic_level())
        keep_fog_only(name)
    else:
        new_level(name)
    spawn_meshes(doc, by_node)
    add_lights(doc, mapping)
    add_sky(name, doc)
    for cam in doc["cameras"]:
        make_camera(f"cam_{cam['name']}_flat", cam, lambda p: C.to_ue(mapping, p), mapping, "flat")
    levels().save_current_level()
    fact(name + " built", {"mapping": mapping})


KEPT = ("DirectionalLight", "SkyLight", "SkyAtmosphere", "ExponentialHeightFog", "VolumetricCloud", "PostProcessVolume", "PlayerStart")


def read_back(actors):
    """What the editor's Basic level brings, property by property (names from the public API; one that does not exist
    is reported, not guessed)."""
    out = {"actors": [a.get_class().get_name() + " " + a.get_actor_label() for a in actors]}
    wanted = C.read_json(JOB["default_look"])["read_back"] if JOB.get("default_look") and os.path.exists(JOB["default_look"]) else {}
    for key, names in wanted.items():
        cls = getattr(unreal, key, None)
        if cls is None or not isinstance(names, list):
            continue
        for actor in actors:
            component = actor.get_component_by_class(cls)
            if component:
                values = out.setdefault(key, {})
                for name in names:
                    try:
                        values[name] = str(component.get_editor_property(name))
                    except Exception:
                        values[name] = "no such property"
    for actor in actors:
        if actor.get_class().get_name() == "PostProcessVolume":
            settings = actor.get_editor_property("settings")
            names = wanted.get("PostProcessSettings of a new PostProcessVolume or camera", [])
            values = out.setdefault("PostProcessVolume", {})
            for name in names:
                try:
                    values[name] = str(settings.get_editor_property(name))
                except Exception:
                    values[name] = "no such property"
    return out


def read_post_process():
    if not JOB.get("default_look") or not os.path.exists(JOB["default_look"]):
        return
    settings, values = unreal.PostProcessSettings(), {}
    for name in C.read_json(JOB["default_look"])["read_back"].get("PostProcessSettings of a new PostProcessVolume or camera", []):
        try:
            values[name] = str(settings.get_editor_property(name))
        except Exception:
            values[name] = "no such property"
    fact("read back post process", values)


def build_template_level(level):
    """The level for the eye: the editor's own Basic template, its values left. setup "untouched": only the sun is
    turned as the file says; "same_light": the sun's strength too, real-time sky light, no fog or clouds; "new_project":
    everything the template has stays, and only the file's objects and camera come."""
    name, setup = level["name"], level["setup"]
    doc = C.read_json(level["doc"])
    mapping, by_node = import_scene(level)
    template = basic_level()
    new_level(name, template)
    actors = list(unreal.get_editor_subsystem(unreal.EditorActorSubsystem).get_all_level_actors())
    fact("read back " + setup, read_back(actors))
    for actor in actors:
        kind = actor.get_class().get_name()
        sky_mesh = "sky" in str(actor.get_actor_label()).lower()
        hide = setup != "new_project" and ((kind not in KEPT and not sky_mesh) or (setup == "same_light" and kind in ("ExponentialHeightFog", "VolumetricCloud")))
        if hide:
            actor.set_actor_hidden_in_game(True)
            actor.set_is_temporarily_hidden_in_editor(True)
            for component in actor.get_components_by_class(unreal.PrimitiveComponent):
                component.set_editor_property("visible", False)
    floor_z = floor_top(actors) if setup == "new_project" else 0.0
    spawn_meshes(doc, by_node, leave_out=("floor", "ground") if setup == "new_project" else (), height=floor_z)
    sun = next((l for l in doc["lights"] if l["type"] == "sun"), None)
    suns = [a for a in actors if a.get_class().get_name() == "DirectionalLight"]
    if setup != "new_project":
        if sun and suns:
            direction = [-v for v in sun["direction_to_sun"]]
            suns[0].set_actor_rotation(unreal.MathLibrary.make_rot_from_x(unreal.Vector(*C.to_ue(mapping, direction, 1.0))), False)
        add_lights(doc, mapping, ("point", "spot", "rect"))
    if setup == "same_light" and suns:
        color, top = C.split_color(sun.get("color", [1, 1, 1]))
        comp = suns[0].get_component_by_class(unreal.LightComponent)
        comp.set_editor_property("intensity", float(sun["illuminance_lux"] * top * above_air(doc)))
        fact("sun lux in " + name, comp.get_editor_property("intensity"))
        comp.set_light_color(colour(color), True)
        fact("light colour " + str([round(float(v), 3) for v in color]), str(comp.get_editor_property("light_color")))  # sRGB-encoded
        comp.set_editor_property("use_temperature", False)
        comp.set_editor_property("light_source_angle", float(sun.get("angular_diameter_deg", 0.533)))
        for actor in actors:
            if actor.get_class().get_name() == "SkyLight":
                actor.get_component_by_class(unreal.SkyLightComponent).set_editor_property("real_time_capture", True)
    for cam in doc["cameras"]:
        make_camera(f"cam_{cam['name']}_default", cam, lambda p: [v + (floor_z if i == 2 else 0.0) for i, v in enumerate(C.to_ue(mapping, p))], mapping, "default")
    levels().save_current_level()
    fact(name + " built", {"mapping": mapping, "template": template})


def make_camera(label, cam, place, mapping, style):
    f = C.norm(C.sub(cam["target"], cam["position"]))
    up = cam.get("up", [0, 1, 0])
    rotation = unreal.MathLibrary.make_rot_from_xz(unreal.Vector(*C.to_ue(mapping, f, 1.0)), unreal.Vector(*C.to_ue(mapping, up, 1.0)))
    actor = spawn(unreal.CameraActor, label, place(cam["position"]), rotation)
    comp = actor.camera_component
    comp.set_editor_property("field_of_view", float(C.horizontal_fov(cam["vfov_deg"])))
    comp.set_editor_property("aspect_ratio", C.FOV_ASPECT)
    comp.set_editor_property("constrain_aspect_ratio", True)
    if style == "flat":
        pp = comp.get_editor_property("post_process_settings")
        values = {"auto_exposure_method": unreal.AutoExposureMethod.AEM_MANUAL, "auto_exposure_apply_physical_camera_exposure": False,
                  "auto_exposure_bias": C.CALIBRATION_BIAS, "bloom_intensity": 0.0, "vignette_intensity": 0.0, "film_grain_intensity": 0.0,
                  "motion_blur_amount": 0.0, "local_exposure_highlight_contrast_scale": 1.0, "local_exposure_shadow_contrast_scale": 1.0,
                  "local_exposure_detail_strength": 1.0, "scene_fringe_intensity": 0.0, "lens_flare_intensity": 0.0,
                  "tone_curve_amount": 0.0, "expand_gamut": 0.0, "blue_correction": 0.0}
        for key, value in values.items():
            try:
                pp.set_editor_property("override_" + key, True)
                pp.set_editor_property(key, value)
            except Exception as error:  # a name that this version spells otherwise: say so, the calibration still holds
                fact("post process " + key, str(error))
        comp.set_editor_property("post_process_settings", pp)
    return actor


def build_perf_level(source, level, camera):
    """A copy of the template level in which the player looks through one camera, for timing the running game."""
    target = f"/Game/Maps/perf_{level}_{camera}"
    levels().load_level("/Game/Maps/" + source)
    actor = actor_by_label(f"cam_{camera}_default")
    actor.set_editor_property("auto_activate_for_player", unreal.AutoReceiveInput.PLAYER0)
    levels().save_current_level()
    if assets.does_asset_exist(target):
        assets.delete_asset(target)
    assets.duplicate_asset("/Game/Maps/" + source, target)
    assets.save_asset(target)
    actor.set_editor_property("auto_activate_for_player", unreal.AutoReceiveInput.DISABLED)
    levels().save_current_level()


# ---------------------------------------------------------------- the scene check

def capture_buffers(shot):
    """Depth, world normal and base colour from a scene capture, as raw floats, row by row from the top."""
    levels().load_level("/Game/Maps/" + shot["level"])
    camera = actor_by_label(f"cam_{shot['camera']}_flat")
    w, h = shot["size"]
    try:
        unreal.AutomationLibrary.finish_loading_before_screenshot()
    except Exception as error:
        fact("finish_loading", str(error))
    capture = spawn(unreal.SceneCapture2D, "check_capture")
    capture.set_actor_location_and_rotation(camera.get_actor_location(), camera.get_actor_rotation(), False, False)
    comp = capture.get_component_by_class(unreal.SceneCaptureComponent2D)
    comp.set_editor_property("fov_angle", camera.camera_component.get_editor_property("field_of_view"))
    comp.set_editor_property("capture_every_frame", False)
    comp.set_editor_property("capture_on_movement", False)
    target = unreal.RenderingLibrary.create_render_target2d(world(), w, h, unreal.TextureRenderTargetFormat.RTF_RGBA32F)
    comp.set_editor_property("texture_target", target)
    os.makedirs(os.path.dirname(shot["out"]), exist_ok=True)
    S = unreal.SceneCaptureSource
    for buffer, source in (("depth", S.SCS_SCENE_DEPTH), ("normal", S.SCS_NORMAL), ("albedo", S.SCS_BASE_COLOR)):
        comp.set_editor_property("capture_source", source)
        comp.capture_scene()
        pixels = unreal.RenderingLibrary.read_render_target_raw(world(), target, False)
        if len(pixels) != w * h:
            raise RuntimeError(f"{len(pixels)} pixels read, {w * h} expected")
        data = array("f")
        for p in pixels:
            data.extend((p.r, p.g, p.b))
        with open(shot["out"] + "." + buffer + ".f32", "wb") as f:
            data.tofile(f)
    unreal.get_editor_subsystem(unreal.EditorActorSubsystem).destroy_actor(capture)


# ---------------------------------------------------------------- sequences and renders

def make_sequence(render, level):
    """A camera cut to the view's camera; for a path its keys, for the switch the lamps' intensities."""
    levels().load_level("/Game/Maps/" + render["level"])
    camera = actor_by_label(f"cam_{render['camera']}_{'default' if render['style'] == 'default' else 'flat'}")
    name = "S_" + render["id"].replace("-", "_")
    seq = make_asset(name, "/Game/Seq", unreal.LevelSequence, unreal.LevelSequenceFactoryNew())
    fps, count = render.get("fps", 60), render["frames"]
    seq.set_display_rate(unreal.FrameRate(fps, 1))
    seq.set_playback_start(0)
    seq.set_playback_end(count)
    binding = seq.add_possessable(camera)
    cut = seq.add_track(unreal.MovieSceneCameraCutTrack).add_section()
    cut.set_range(0, count)
    try:
        cut.set_camera_binding_id(seq.get_binding_id(binding))
    except Exception:
        link = unreal.MovieSceneObjectBindingID()
        link.set_editor_property("guid", binding.get_id())
        cut.set_camera_binding_id(link)

    def keys(channel, values, constant=False):
        for frame, value in values:
            if constant:
                channel.add_key(unreal.FrameNumber(frame), value, interpolation=unreal.MovieSceneKeyInterpolation.CONSTANT)
            else:
                channel.add_key(unreal.FrameNumber(frame), value)

    if render.get("path"):
        doc = C.read_json(level["doc"])
        mapping = STATE["facts"][render["level"] + " built"]["mapping"]
        section = binding.add_track(unreal.MovieScene3DTransformTrack).add_section()
        section.set_range(0, count)
        places, turns, previous = [], [], None
        for i in range(count):
            t = i / fps
            a, b = doc["path"][0], doc["path"][-1]
            for k0, k1 in zip(doc["path"], doc["path"][1:]):
                if k0["t"] <= t <= k1["t"]:
                    a, b = k0, k1
                    break
            u = 0 if b["t"] == a["t"] else min(max((t - a["t"]) / (b["t"] - a["t"]), 0), 1)
            position = [x + (y - x) * u for x, y in zip(a["position"], b["position"])]
            target = [x + (y - x) * u for x, y in zip(a["target"], b["target"])]
            places.append(C.to_ue(mapping, position))
            r = unreal.MathLibrary.make_rot_from_xz(unreal.Vector(*C.to_ue(mapping, C.norm(C.sub(target, position)), 1.0)),
                                                    unreal.Vector(*C.to_ue(mapping, [0, 1, 0], 1.0)))
            angles = [r.roll, r.pitch, r.yaw]
            if previous:  # no jump by a whole turn between two keys
                angles = [v - 360 * round((v - p) / 360) for v, p in zip(angles, previous)]
            previous = angles
            turns.append(angles)
        channels = section.get_all_channels()
        for c in range(3):
            keys(channels[c], [(i, p[c]) for i, p in enumerate(places)])
            keys(channels[3 + c], [(i, a[c]) for i, a in enumerate(turns)])
        for c in range(3):
            channels[6 + c].set_default(1.0)
    if render.get("switch_at") is not None:
        for name_of_light in render["lamps"]:
            actor = actor_by_label("light_" + name_of_light)
            comp = actor.get_component_by_class(unreal.LightComponent)
            lamp = seq.add_possessable(comp)
            track = lamp.add_track(unreal.MovieSceneFloatTrack)
            track.set_property_name_and_path("Intensity", "Intensity")
            section = track.add_section()
            section.set_range(0, count)
            on = comp.get_editor_property("intensity")
            keys(section.get_all_channels()[0], [(0, on), (render["switch_at"], 0.0)], constant=True)
    assets.save_asset("/Game/Seq/" + name)
    return "/Game/Seq/" + name


def configure(job, render):
    config = job.get_configuration()
    setting = lambda cls: config.find_or_add_setting_by_class(cls)
    setting(unreal.MoviePipelineDeferredPassBase)
    setting(unreal.MoviePipelineImageSequenceOutput_EXR if render["format"] == "exr" else unreal.MoviePipelineImageSequenceOutput_PNG)
    out = setting(unreal.MoviePipelineOutputSetting)
    out.set_editor_property("output_directory", unreal.DirectoryPath(render["out"]))
    out.set_editor_property("output_resolution", unreal.IntPoint(*render["size"]))
    out.set_editor_property("file_name_format", "frame.{frame_number}")
    out.set_editor_property("zero_pad_frame_numbers", 4)
    out.set_editor_property("override_existing_output", True)
    aa = setting(unreal.MoviePipelineAntiAliasingSetting)
    aa.set_editor_property("spatial_sample_count", 1)
    aa.set_editor_property("temporal_sample_count", 1)
    aa.set_editor_property("engine_warm_up_count", 32)
    aa.set_editor_property("render_warm_up_count", render["warm"])
    aa.set_editor_property("render_warm_up_frames", True)
    aa.set_editor_property("use_camera_cut_for_warm_up", False)
    if render["style"] == "flat":
        setting(unreal.MoviePipelineColorSetting).set_editor_property("disable_tone_curve", True)
    cvars = setting(unreal.MoviePipelineConsoleVariableSetting)
    values = {"r.Lumen.HardwareRayTracing": 1 if render["tracing"] == "hw" else 0, "r.ScreenPercentage": 100}
    if render["style"] == "flat":
        values.update({"r.MotionBlurQuality": 0, "r.DefaultFeature.MotionBlur": 0})
    for key, value in values.items():
        cvars.add_or_update_console_variable(key, float(value))


class Renderer:
    """One Movie Render Queue job at a time in the editor (play-in-editor executor)."""

    def __init__(self):
        self.finished, self.success, self.executor = False, False, None

    def on_finished(self, executor, success):
        self.finished, self.success = True, bool(success)

    def start(self, render, sequence):
        subsystem = unreal.get_editor_subsystem(unreal.MoviePipelineQueueSubsystem)
        queue = subsystem.get_queue()
        queue.delete_all_jobs()
        job = queue.allocate_new_job(unreal.MoviePipelineExecutorJob)
        job.set_editor_property("job_name", render["id"])
        job.set_editor_property("map", unreal.SoftObjectPath("/Game/Maps/" + render["level"]))
        job.set_editor_property("sequence", unreal.SoftObjectPath(sequence))
        configure(job, render)
        self.finished = False
        self.executor = subsystem.render_queue_with_executor(unreal.MoviePipelinePIEExecutor)
        self.executor.on_executor_finished_delegate.add_callable_unique(self.on_finished)


# ---------------------------------------------------------------- the run, one step per tick

def stop_reason():
    free = C.free_gb(os.path.dirname(STATE_PATH))
    if free < JOB.get("min_free_gb", C.MIN_FREE_GB):
        return f"only {free:.1f} GB of disk left"
    if C.memory_pressure() >= C.CRITICAL_PRESSURE:
        return "the system reports critical memory pressure"
    if os.path.exists(JOB["stop_file"]):
        return "asked to stop"
    return None


def steps():
    by_name = {l["name"]: l for l in JOB["levels"]}
    renderer = Renderer()

    def attempt(key, work):
        if key in STATE["done"]:
            return
        log("start " + key)
        started = time.time()
        try:
            work()
            done(key, {"seconds": round(time.time() - started, 1)})
            log(f"done {key} in {time.time() - started:.0f} s")
        except WrongLevel:
            raise
        except Exception:
            failed(key, traceback.format_exc())

    for item in JOB["order"]:
        reason = stop_reason()
        if reason:
            fact("stopped", reason)
            log("STOPPED: " + reason)
            return
        kind, key = item["kind"], item["key"]
        if kind == "level":
            attempt(key, lambda: (build_template_level if by_name[item["level"]].get("setup") else build_level)(by_name[item["level"]]))
        elif kind == "perf_level":
            attempt(key, lambda: build_perf_level(item["source"], item["level"], item["camera"]))
        elif kind == "geometry":
            attempt(key, lambda: capture_buffers(item))
        elif kind == "render" and key not in STATE["done"]:
            if "level:" + item["level"] not in STATE["done"]:
                failed(key, "its level was not built")
                continue
            log("start " + key)
            started = time.time()
            try:
                renderer.start(item, make_sequence(item, by_name[item["level"]]))
            except Exception:
                failed(key, traceback.format_exc())
                continue
            while not renderer.finished:
                yield
            written = len([f for f in os.listdir(item["out"]) if f.endswith("." + item["format"])]) if os.path.isdir(item["out"]) else 0
            if renderer.success and written >= item["frames"]:
                done(key, {"seconds": round(time.time() - started, 1), "files": written})
                log(f"done {key} in {time.time() - started:.0f} s")
            else:
                failed(key, f"Movie Render Queue: success {renderer.success}, {written} of {item['frames']} files")
        yield


STEPS = steps()
HANDLE = None
WAITED = [0.0]
BUSY = [False]  # an import shows a progress window and so calls the editor's tick, and this one, while a step is under way


def tick(delta):
    if BUSY[0]:
        return
    WAITED[0] += delta
    if WAITED[0] < 2.0 and HANDLE is not None and not STATE["facts"].get("ticking"):
        return  # the editor finishes its start-up first
    if not STATE["facts"].get("ticking"):
        fact("ticking", True)
        fact("engine", str(unreal.SystemLibrary.get_engine_version()))
        read_post_process()
    BUSY[0] = True
    try:
        next(STEPS)
    except StopIteration:
        finish()
    except WrongLevel as error:  # neither done nor failed: run.py ends with this, and the next start tries it again
        fact("stopped", str(error))
        log("STOPPED: " + str(error))
        finish()
    except Exception:
        failed("batch", traceback.format_exc())
        finish()
    finally:
        BUSY[0] = False


def finish():
    unreal.unregister_slate_post_tick_callback(HANDLE)
    STATE["facts"].pop("ticking", None)
    fact("session finished", time.strftime("%H:%M:%S"))
    log("session finished")
    unreal.SystemLibrary.quit_editor()


STATE["facts"].pop("ticking", None)
STATE["facts"].pop("stopped", None)
STATE["facts"].pop("session finished", None)
log("batch loaded")
HANDLE = unreal.register_slate_post_tick_callback(tick)
