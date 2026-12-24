#!/usr/bin/env python3
"""The Unreal side of the comparison, unattended and resumable. Run it alone on the machine:

    python3 benchmarks/unreal/run.py                 everything, in the order of its value
    python3 benchmarks/unreal/run.py prepare         no Unreal: project, scenes, job list (safe at any time)
    python3 benchmarks/unreal/run.py check|render|perf|evaluate

Start it again after a stop or a crash: what is done is kept. To stop: touch <work>/STOP. It stops by itself below
15 GB of free disk or at critical memory pressure. Nothing of another Unreal project is read or written; shader and
derived data caches are kept below <work>.
"""
import argparse
import csv
import glob
import json
import os
import re
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, HERE)
import common as C  # noqa: E402

UNREAL = "/Users/Shared/Epic Games/UE_5.8/Engine/Binaries/Mac/UnrealEditor"
STALL_MINUTES, IDLE_MINUTES = 60, 15  # hung: no log line for an hour, or none for 15 minutes with no CPU in use
LOAD_MINUTES = 6  # from the editor's start to the batch script's first line
PERF_VIEWS = [("village_day", None), ("stage3", "main"), ("stage3", "room_b"), ("stage3_overlap", "main"), ("village_night", None)]
PERF_FRAMES, PERF_KEPT = 1800, 600


def log(work, line):
    text = time.strftime("%H:%M:%S ") + line
    print(text, flush=True)
    with open(os.path.join(work, "run.log"), "a") as f:
        f.write(text + "\n")


# ---------------------------------------------------------------- the project

def write_project(work):
    project = os.path.join(work, "AetherCompare")
    os.makedirs(os.path.join(project, "Config"), exist_ok=True)
    os.makedirs(os.path.join(project, "Content"), exist_ok=True)
    plugins = ["PythonScriptPlugin", "EditorScriptingUtilities", "SequencerScripting", "MovieRenderPipeline", "Interchange", "InterchangeEditor"]
    off = ["ModelingToolsEditorMode", "Paper2D"]
    C.write_json(os.path.join(project, "AetherCompare.uproject"), {
        "FileVersion": 3, "EngineAssociation": "5.8", "Category": "", "Description": "Aether against Lumen, same scene files",
        "Plugins": [{"Name": n, "Enabled": True} for n in plugins] + [{"Name": n, "Enabled": False} for n in off]})
    with open(os.path.join(project, "Config", "DefaultEngine.ini"), "w") as f:
        f.write("""[/Script/EngineSettings.GameMapsSettings]
EditorStartupMap=/Engine/Maps/Entry.Entry
GameDefaultMap=/Engine/Maps/Entry.Entry

[/Script/MacTargetPlatform.MacTargetSettings]
-TargetedRHIs=SF_METAL_SM5
+TargetedRHIs=SF_METAL_SM6

[/Script/Engine.RendererSettings]
r.DynamicGlobalIlluminationMethod=1
r.ReflectionMethod=1
r.Shadow.Virtual.Enable=1
r.GenerateMeshDistanceFields=True
r.RayTracing=True
r.SkinCache.CompileShaders=True
r.Lumen.HardwareRayTracing=True
r.AllowStaticLighting=False
r.DefaultFeature.AutoExposure.ExtendDefaultLuminanceRange=True

[DevOptions.Shaders]
; 16 GB, shared with other apps: fewer shader compile workers (of 10 cores) so that they do not push the Mac into swap
NumUnusedShaderCompilingThreads=4
NumUnusedShaderCompilingThreadsDuringGame=4
""")
    with open(os.path.join(project, "Config", "DefaultEditorPerProjectUserSettings.ini"), "w") as f:
        f.write("[/Script/UnrealEd.EditorPerformanceSettings]\nbThrottleCPUWhenNotForeground=False\n")
    return project


# ---------------------------------------------------------------- scenes and jobs

def scene_files(a):
    """{scene: (JSON, GLB)} from the generator, reduced as for the gate (what engine and path tracer get), and the
    village as it was exported."""
    sys.path.insert(1, a.gate_dir)
    import gate_scene
    out = {}
    starter = os.path.join(a.village or "", "starter_day.json")
    if a.village and os.path.exists(starter):
        out["starter"] = (starter, os.path.join(a.village, C.read_json(starter).get("geometry", "starter.glb")))
    for name in ("stage3", "stage3_overlap", "stage3_sealed"):
        paths = gate_scene.prepare(name, os.path.join(a.work, "scenes"))
        out[name] = (paths["static"], paths["glb"])
    for when in ("day", "evening", "night"):
        path = os.path.join(a.village or "", f"village_{when}.json")
        if a.village and os.path.exists(path):
            doc = C.read_json(path)
            out["village_" + when] = (path, os.path.join(a.village, doc.get("geometry", "village.glb")))
    return out


def cameras_of(doc, camera):
    return camera or doc["cameras"][0]["name"]


def render_item(work, level, camera, style, size, tracing, frames, warm, fmt, **extra):
    name = f"{level}-{camera}-{extra.pop('kind', style)}-{size[0]}x{size[1]}-lumen_{tracing}"
    return dict(kind="render", key="render:" + name, id=name, level=level, camera=camera, style=style, size=list(size),
                tracing=tracing, frames=frames, warm=warm, format=fmt, out=os.path.join(work, "renders", name), **extra)


def job_list(a, scenes):
    """The levels and, in the order of their value, the steps."""
    work = a.work
    levels, calib = [], []
    plane = os.path.join(work, "scenes", "calib", "plane.glb")
    os.makedirs(os.path.dirname(plane), exist_ok=True)
    bounds = C.write_uniform_glb_plane(plane, "floor", 4.0)
    # A flat square fits several axis mappings; a second mesh off the axes settles which.
    for name, (doc, expected) in C.calibration_scenes().items():
        path = os.path.join(work, "scenes", "calib", name + ".json")
        C.write_json(path, dict(doc, expected_nits=expected))
        levels.append({"name": name, "doc": path, "glb": "marker+plane", "bounds": None})
    marked = os.path.join(work, "scenes", "calib", "plane_marked.glb")
    marked_bounds = write_marked_plane(marked)
    for level in levels:
        level.update(glb=marked, bounds=marked_bounds, scene=level["name"])  # each has a material of its own
    for name, (path, glb) in scenes.items():
        baked = os.path.join(work, "scenes", "baked", name + ".glb")
        if not os.path.exists(baked) or os.path.getmtime(baked) < os.path.getmtime(glb):
            bounds = C.bake_glb(glb, baked)
            C.write_json(baked + ".bounds.json", bounds)
        base = {"scene": name, "doc": path, "glb": baked, "bounds": C.read_json(baked + ".bounds.json")}
        levels.append(dict(base, name=name))
        # For the eye: the editor's Basic template, as <village>/default_look.json says.
        setups = ["same_light"] + (["new_project"] if name == "starter" else []) + (["untouched"] if name == "village_day" else [])
        levels += [dict(base, name=f"tmpl_{name}_{setup}", setup=setup) for setup in setups]
    by_name = {l["name"]: l for l in levels}

    level_step = lambda n: {"kind": "level", "key": "level:" + n, "level": n}
    check, render = [], []
    for name in C.calibration_scenes():
        check.append(level_step(name))
        check.append(render_item(work, name, "main", "flat", (320, 180), "hw", 4, 32, "exr", kind="calib"))
    views = []
    for scene, camera in C.VIEWS:
        if scene in by_name:
            views.append((scene, cameras_of(C.read_json(by_name[scene]["doc"]), camera)))
    for scene, camera in views[:2]:  # the village by day and stage3 main: checked before anything is rendered
        check.append(level_step(scene))
        check.append({"kind": "geometry", "key": f"geometry:{scene}-{camera}", "level": scene, "camera": camera,
                      "size": [1280, 720], "out": os.path.join(work, "geometry", f"{scene}-{camera}")})
    flat = lambda s, c, size, tracing: render_item(work, s, c, "flat", size, tracing, C.AVERAGED, C.WARM, "exr")
    # For the eye: automatic exposure needs some ten seconds of pictures to stand still.
    eye = lambda s, c, size, tracing, setup="same_light": render_item(
        work, f"tmpl_{s}_{setup}", c, "default", size, tracing, 1, C.EYE_WARM, "png", scene=s, setup=setup, kind="default-" + setup)
    pictures_of = lambda s, c, size, tracing: [level_step(f"tmpl_{s}_same_light"), eye(s, c, size, tracing)]
    first, later = [], []
    for scene, camera in views:
        first += [level_step(scene), flat(scene, camera, C.SIZES[0], "hw"), flat(scene, camera, C.SIZES[0], "sw")]
        first += pictures_of(scene, camera, C.SIZES[1], "hw")
        if scene == "village_day":
            first += [level_step("tmpl_village_day_untouched"), eye(scene, camera, C.SIZES[1], "hw", "untouched")]
        later += [eye(scene, camera, C.SIZES[1], "sw"), flat(scene, camera, C.SIZES[1], "hw"), flat(scene, camera, C.SIZES[1], "sw"),
                  eye(scene, camera, C.SIZES[0], "hw"), eye(scene, camera, C.SIZES[0], "sw")]
    others = []  # the village's other cameras
    for scene, main_camera in views:
        if scene.startswith("village"):
            for cam in C.read_json(by_name[scene]["doc"])["cameras"]:
                if cam["name"] != main_camera:
                    others += pictures_of(scene, cam["name"], C.SIZES[1], "hw")
    if "starter" in by_name:
        camera = cameras_of(C.read_json(by_name["starter"]["doc"]), None)
        check.append(level_step("tmpl_starter_new_project"))  # early: it also reads back what the template brings
        first += [eye("starter", camera, C.SIZES[1], "hw", "new_project"), level_step("tmpl_starter_same_light"),
                  eye("starter", camera, C.SIZES[1], "hw")]
    motion = []
    if "stage3" in by_name:
        lamps = [l["name"] for l in C.read_json(by_name["stage3"]["doc"])["lights"] if l["type"] != "sun"]
        for tracing in C.TRACING:
            motion.append(render_item(work, "stage3", "main", "flat", C.SIZES[0], tracing, C.FLICKER_FRAMES, C.WARM, "exr", kind="flicker"))
            motion.append(render_item(work, "stage3", "main", "flat", C.SIZES[0], tracing, C.SWITCH_AT + C.SWITCH_AFTER, C.WARM, "exr",
                                      kind="switch", switch_at=C.SWITCH_AT, lamps=lamps))
    if "village_day" in by_name and C.read_json(by_name["village_day"]["doc"]).get("path"):
        camera = cameras_of(C.read_json(by_name["village_day"]["doc"]), None)
        for tracing in C.TRACING:
            motion.append(render_item(work, "tmpl_village_day_same_light", camera, "default", C.SIZES[1], tracing, 300, C.EYE_WARM,
                                      "png", kind="path", fps=30, path=True, scene="village_day"))
    perf_levels = [{"kind": "perf_level", "key": f"perf_level:{s}-{c}", "level": s, "camera": c}
                   for s, c in [(s, cameras_of(C.read_json(by_name[s]["doc"]), c)) for s, c in PERF_VIEWS if s in by_name]]
    for step in perf_levels:
        step["source"] = f"tmpl_{step['level']}_same_light"  # speed at Unreal's own settings
    if a.less:  # what the comparison needs; the rest repeats it in another size or with the other tracing
        others = [s for s in others if "village_day" in s["key"]]
        motion = [s for s in motion if not (s.get("path") and s["tracing"] == "sw")]
        later = []
    render = first + others + motion + perf_levels + later
    return levels, check, render


def write_marked_plane(path):
    """The calibration plane and a small block far off to one side, so that the importer's axes can be told apart."""
    import struct
    from array import array
    bounds = {}
    C.write_uniform_glb_plane(path, "floor", 4.0)
    data = open(path, "rb").read()
    jlen = struct.unpack_from("<I", data, 12)[0]
    doc, blob = json.loads(data[20:20 + jlen]), bytearray(data[28 + jlen:])
    positions = array("f", [30, 0, 10, 30, 0, 11, 31, 2, 10])
    offset = len(blob)
    blob += positions.tobytes() + array("f", [0, 0, 1] * 3).tobytes() + array("f", [0] * 6).tobytes() + array("I", [0, 1, 2]).tobytes()
    views = doc["bufferViews"]
    for length in (36, 36, 24, 12):
        views.append({"buffer": 0, "byteOffset": offset, "byteLength": length})
        offset += length
    n = len(doc["accessors"])
    doc["accessors"] += [{"bufferView": len(views) - 4, "componentType": 5126, "count": 3, "type": "VEC3", "min": [30, 0, 10], "max": [31, 2, 11]},
                         {"bufferView": len(views) - 3, "componentType": 5126, "count": 3, "type": "VEC3"},
                         {"bufferView": len(views) - 2, "componentType": 5126, "count": 3, "type": "VEC2"},
                         {"bufferView": len(views) - 1, "componentType": 5125, "count": 3, "type": "SCALAR"}]
    doc["meshes"].append({"name": "marker", "primitives": [{"attributes": {"POSITION": n, "NORMAL": n + 1, "TEXCOORD_0": n + 2}, "indices": n + 3, "material": 0}]})
    doc["nodes"].append({"name": "marker", "mesh": 1})
    doc["scenes"][0]["nodes"].append(1)
    doc["buffers"][0]["byteLength"] = len(blob)
    text = json.dumps(doc).encode()
    text += b" " * (-len(text) % 4)
    with open(path, "wb") as f:
        f.write(struct.pack("<4sII", b"glTF", 2, 28 + len(text) + len(blob)))
        f.write(struct.pack("<I4s", len(text), b"JSON") + text)
        f.write(struct.pack("<I4s", len(blob), b"BIN\0") + bytes(blob))
    bounds["floor"] = ([-4.0, 0.0, -4.0], [4.0, 0.0, 4.0])
    bounds["marker"] = ([30, 0, 10], [31, 2, 11])
    return bounds


def prepare(a):
    os.makedirs(os.path.join(a.work, "logs"), exist_ok=True)
    project = write_project(a.work)
    scenes = scene_files(a)
    missing = [n for n in ("village_day", "village_evening", "village_night") if n not in scenes]
    if missing:
        log(a.work, f"WARNING: no village export for {', '.join(missing)} (--village {a.village}); those views are left out")
    levels, check, render = job_list(a, scenes)
    # Session a, small: the village by day and stage3 main as stills, both ways. Its steps are steps of "render" too.
    wanted = []
    for scene in ("village_day", "stage3"):
        wanted += [f"level:{scene}", f"level:tmpl_{scene}_same_light"]
    small = []
    for step in render:
        still = step["kind"] == "render" and step.get("size") == [1280, 720] and step.get("style") == "flat"
        eye = step["kind"] == "render" and step.get("setup") == "same_light" and step.get("size") == [1920, 1080] and step["tracing"] == "hw"
        mine = step.get("camera") == "main" and ("-flat-" in step["key"] or "-default-" in step["key"]) and step.get("scene", step.get("level")) in ("village_day", "stage3") and (still or eye) and not step.get("path")
        if step["key"] in wanted or mine:
            if step["key"] not in [x["key"] for x in small]:
                small.append(step)
    for name, order in (("check", check), ("a", small), ("render", render)):
        C.write_json(os.path.join(a.work, f"job_{name}.json"), {
            "levels": levels, "order": order, "state": os.path.join(a.work, "state.json"), "log": os.path.join(a.work, "batch.log"),
            "stop_file": os.path.join(a.work, "STOP"), "min_free_gb": a.min_free_gb,
            "default_look": os.path.join(a.village or "", "default_look.json")})
    renders = [s for s in check + render if s["kind"] == "render"]
    log(a.work, f"prepared: project {project}, {len(scenes)} scenes, {len(levels)} levels, {len(renders)} renders, "
                f"{sum(r['frames'] for r in renders)} pictures; {C.free_gb(a.work):.1f} GB free")
    return project


# ---------------------------------------------------------------- running the editor

def environment(a, job=None):
    env = dict(os.environ)
    env["UE-LocalDataCachePath"] = os.path.join(a.work, "ddc")
    env["UE-ZenDataPath"] = os.path.join(a.work, "zen")
    if job:
        env["AETHER_UE_JOB"] = job
    return env


def cache_arguments(a):
    return [f"-LocalDataCachePath={os.path.join(a.work, 'ddc')}", f"-ZenDataPath={os.path.join(a.work, 'zen')}"]


def end(process):
    for sig, wait in ((signal.SIGTERM, 30), (signal.SIGKILL, 10)):
        try:
            os.killpg(process.pid, sig)
        except ProcessLookupError:
            return
        try:
            process.wait(wait)
            return
        except subprocess.TimeoutExpired:
            pass


def footprint_mb(pid):
    try:
        text = subprocess.run(["/usr/bin/footprint", "-p", str(pid)], capture_output=True, text=True, timeout=60).stdout
    except (OSError, subprocess.TimeoutExpired):
        return None
    m = re.search(r"Footprint:\s*([\d.]+)\s*(KB|MB|GB)", text)
    return float(m[1]) * {"KB": 1 / 1024, "MB": 1, "GB": 1024}[m[2]] if m else None


def activity(pid):
    """(CPU % of the editor, number of shader compile workers, their CPU %, their memory in MB)."""
    text = subprocess.run(["/bin/ps", "-axo", "pid=,pcpu=,rss=,comm="], capture_output=True, text=True, timeout=30).stdout
    editor, count, cpu, memory = 0.0, 0, 0.0, 0.0
    for line in text.splitlines():
        parts = line.split(None, 3)
        if len(parts) < 4:
            continue
        if int(parts[0]) == pid:
            editor = float(parts[1])
        elif "ShaderCompileWorker" in parts[3]:
            count, cpu, memory = count + 1, cpu + float(parts[1]), memory + int(parts[2]) / 1024
    return editor, count, cpu, memory


def sysctl(name):
    try:
        return subprocess.run(["/usr/sbin/sysctl", "-n", name], capture_output=True, text=True, timeout=10).stdout.strip()
    except (OSError, subprocess.TimeoutExpired):
        return ""


def swap_used_gb():
    m = re.search(r"used = ([\d.]+)M", sysctl("vm.swapusage"))
    return float(m[1]) / 1024 if m else 0.0


def said_loaded(path, offset):
    """Whether ue_batch.py has written its first line into batch.log after `offset` (bytes)."""
    if not os.path.exists(path):
        return False
    with open(path, "rb") as f:
        f.seek(offset)
        return b"batch loaded" in f.read()


def watched(a, command, log_path, limit_minutes, env, sample=None, loaded=None):
    """Runs one editor or game process; ends it for too little disk, critical memory, the STOP file, a batch script
    that never starts (loaded: says whether it has), silence or the time limit. Returns (exit code or None, why it was
    ended or None, seconds)."""
    started = changed = time.time()
    size, critical, said, seen = -1, 0, 0.0, 0
    swapped = swap_used_gb()
    with open(log_path, "w") as out:
        process = subprocess.Popen(command, stdout=out, stderr=subprocess.STDOUT, env=env, start_new_session=True)
    why = None
    try:
        while process.poll() is None:
            time.sleep(10)
            now = time.time()
            editor, workers, worker_cpu, worker_mb = activity(process.pid)
            if os.path.getsize(log_path) != size:
                size, changed = os.path.getsize(log_path), now
            working = now if worker_cpu + editor > 20 else locals().get("working", now)
            swap = swap_used_gb()
            if now - said >= 60:
                said = now
                log(a.work, f"alive {(now - started) / 60:.0f} min: editor CPU {editor:.0f}%, {workers} shader workers CPU {worker_cpu:.0f}% "
                            f"{worker_mb:.0f} MB, log +{(size - seen) / 1024:.0f} KB, memory free {sysctl('kern.memorystatus_level')}%, "
                            f"swap {swap:.1f} GB, disk {C.free_gb(a.work):.1f} GB")
                seen = size
            critical = critical + 1 if C.memory_pressure() >= C.CRITICAL_PRESSURE else 0
            if C.free_gb(a.work) < a.min_free_gb:
                why = f"less than {a.min_free_gb} GB of disk free"
            elif swap - swapped > a.max_swap_gb:
                why = f"swap grew by more than {a.max_swap_gb} GB"
            elif critical >= 3:
                why = "critical memory pressure for 30 s"
            elif os.path.exists(os.path.join(a.work, "STOP")):
                why = "STOP file"
            elif loaded and now - started > LOAD_MINUTES * 60 and not loaded():
                why = (f"the batch script did not start within {LOAD_MINUTES} minutes (no 'batch loaded' in batch.log): "
                       f"look for 'Cmd: py' and dialogs in {log_path}")
            elif now - changed > STALL_MINUTES * 60 or now - max(changed, working) > IDLE_MINUTES * 60:
                why = f"hung: no new log line for {(now - changed) / 60:.0f} minutes"
            elif now - started > limit_minutes * 60:
                why = f"over the limit of {limit_minutes} minutes"
            if why:
                log(a.work, "ending Unreal: " + why)
                break
            if sample:
                sample(process.pid, now - started)
    finally:
        if process.poll() is None:
            end(process)
    return process.returncode, why, time.time() - started


def missing_packages(log_path):
    """{package of the project that could not be had: the package that wanted it}, from an editor or game log. Such a
    level loads with something missing (a black sky) and renders without complaint."""
    out = {}
    if os.path.exists(log_path):
        with open(log_path, errors="replace") as f:
            for wanted_by, name in re.findall(r"load package (/Game/\S+?), a dependent package (/Game/\S+) \([0-9A-F]+\) was not available", f.read()):
                out[name] = wanted_by
    return out


def editor_session(a, project, name):
    """One job file, restarted after a crash. A step that was under way at two crashes is given up."""
    job = os.path.join(a.work, f"job_{name}.json")
    order = C.read_json(job)["order"]
    state_path = os.path.join(a.work, "state.json")
    for attempt in range(1, a.restarts + 2):
        state = C.read_json(state_path) if os.path.exists(state_path) else {"done": {}, "failed": {}, "facts": {}}
        left = [s["key"] for s in order if s["key"] not in state["done"] and s["key"] not in state["failed"]]
        if not left:
            break
        number = 1 + len(glob.glob(os.path.join(a.work, "logs", f"{name}_*.log")))
        path = os.path.join(a.work, "logs", f"{name}_{number}.log")
        log(a.work, f"{name}: {len(left)} of {len(order)} steps to do, editor start {attempt}; log {path}")
        command = [a.unreal, os.path.join(project, "AetherCompare.uproject"), f'-ExecCmds=py {os.path.join(HERE, "ue_batch.py")}',  # no quotes inside: on macOS they end the command
                   "-unattended", "-nosplash", "-nopause", "-nosound", "-stdout", "-FullStdOutLogOutput"] + cache_arguments(a)
        started_log = os.path.join(a.work, "batch.log")
        seen = os.path.getsize(started_log) if os.path.exists(started_log) else 0
        before_run = set(state["done"])
        code, why, seconds = watched(a, command, path, a.session_minutes, environment(a, job),
                                     loaded=lambda: said_loaded(started_log, seen))
        log(a.work, f"{name}: editor ended with {code} after {seconds / 60:.1f} min")
        state = C.read_json(state_path) if os.path.exists(state_path) else state
        broken = missing_packages(path)
        if broken:
            done_before = before_run
            spoiled = [k for k in state["done"] if k not in done_before]
            for k in spoiled:
                del state["done"][k]  # made in a run that lacked something: made again at the next start
            C.write_json(state_path, state)
            listed = ", ".join(f"{m} (for {w})" for m, w in sorted(broken.items()))
            log(a.work, f"{name}: PACKAGES NOT AVAILABLE: {listed}; {len(spoiled)} steps of this run count as not done; log {path}")
            raise SystemExit("packages not available: " + listed)
        if why and not why.startswith(("nothing written", "over the limit")) or state["facts"].get("stopped"):
            raise SystemExit("stopped: " + (why or state["facts"]["stopped"]) + ". Start again to go on.")
        if state["facts"].get("session finished"):
            break
        under_way = None
        if os.path.exists(started_log):
            with open(started_log) as f:
                f.seek(seen)
                for line in f:
                    m = re.match(r"\S+ start (\S+)", line)
                    under_way = m[1] if m else under_way
        if under_way and under_way not in state["done"]:
            crashes = state["facts"].get("crashes " + under_way, 0) + 1
            state["facts"]["crashes " + under_way] = crashes
            if crashes >= 2:
                state["failed"][under_way] = "the editor ended twice during this step; see " + path
            C.write_json(state_path, state)
        elif "batch loaded" not in (open(started_log).read()[seen:] if os.path.exists(started_log) else ""):
            raise SystemExit(f"the editor ended before the batch script ran; read {path}")
    state = C.read_json(state_path)
    failed = {s["key"]: state["failed"][s["key"]].strip().splitlines()[-1] for s in order if s["key"] in state["failed"]}
    for key, error in failed.items():
        log(a.work, f"{name}: FAILED {key}: {error}")
    log(a.work, f"{name}: {sum(s['key'] in state['done'] for s in order)} of {len(order)} steps done, {len(failed)} failed")
    return not failed


# ---------------------------------------------------------------- speed of the running game

def read_csv_profile(path):
    """{column: [values]} of an Unreal CSV capture; the header may also be repeated at the end."""
    csv.field_size_limit(1 << 27)
    with open(path, newline="") as f:
        rows = [r for r in csv.reader(f) if r]
    header = next((r for r in reversed(rows) if "FrameTime" in r), None)
    if header is None:
        return {}
    out = {name: [] for name in header}
    for r in rows:
        if r is header or "FrameTime" in r or r[0].startswith("["):
            continue
        for name, value in zip(header, r):
            try:
                out[name].append(float(value))
            except ValueError:
                pass
    return out


def median(values):
    s = sorted(values)
    return (s[len(s) // 2] + s[(len(s) - 1) // 2]) / 2 if s else None


def perf_numbers(columns, kept=PERF_KEPT, half=30):
    """Medians of the last `kept` frames, and whether the medians of its stretches agree within 5 %."""
    out = {}
    for name in ("FrameTime", "GameThreadTime", "RenderThreadTime", "GPUTime", "RHIThreadTime"):
        values = columns.get(name, [])[-kept:]
        if values:
            out[name + "_ms"] = median(values)
    values = columns.get("FrameTime", [])[-kept:]
    if len(values) >= 4 * half:
        stretches = [median(values[i:i + half]) for i in range(0, len(values) - half + 1, half)]
        out.update(frames=len(values), p95_ms=sorted(values)[int(0.95 * (len(values) - 1))], spread=max(stretches) / min(stretches) - 1)
        out["steady"] = out["spread"] <= 0.05
    return out


def cache_sizes(work):
    out = {}
    for name in ("ddc", "zen", "AetherCompare/DerivedDataCache", "AetherCompare/Saved", "AetherCompare/Intermediate", "AetherCompare/Content"):
        path = os.path.join(work, name)
        total = 0
        for base, _, names in os.walk(path):
            total += sum(os.path.getsize(os.path.join(base, n)) for n in names if not os.path.islink(os.path.join(base, n)))
        out[name] = round(total / 1e9, 2)
    return out


def perf(a, project):
    job = C.read_json(os.path.join(a.work, "job_render.json"))
    state = C.read_json(os.path.join(a.work, "state.json"))
    saved = os.path.join(a.work, "perf.json")
    results = C.read_json(saved) if os.path.exists(saved) else {}
    profiles = os.path.join(project, "Saved", "Profiling", "CSV")
    for step in [s for s in job["order"] if s["kind"] == "perf_level" and s["key"] in state["done"]]:
        for tracing in C.TRACING:
            for percentage in ("100", "default"):
                key = f"{step['level']}-{step['camera']}-lumen_{tracing}-screen_{percentage}"
                if a.less and (step["camera"] == "room_b" or "overlap" in step["level"]):
                    continue
                if key in results and results[key].get("frames"):
                    continue
                commands = ["r.VSync 0", "t.MaxFPS 0", f"r.Lumen.HardwareRayTracing {1 if tracing == 'hw' else 0}"]
                if percentage == "100":
                    commands.append("r.ScreenPercentage 100")
                commands.append("r.ScreenPercentage")  # prints the value in use to the log
                before = set(glob.glob(os.path.join(profiles, "*.csv")))
                command = [a.unreal, os.path.join(project, "AetherCompare.uproject"), f"/Game/Maps/perf_{step['level']}_{step['camera']}",
                           "-game", "-windowed", "-ResX=1920", "-ResY=1080", "-ForceRes", "-NoVSync", "-unattended", "-nosplash",
                           "-nosound", "-stdout", "-FullStdOutLogOutput", f"-ExecCmds={','.join(commands)}",
                           f"-csvCaptureFrames={PERF_FRAMES}", "-csvGpuStats", "-ExitAfterCsvProfiling"] + cache_arguments(a)
                memory = []
                path = os.path.join(a.work, "logs", f"perf_{key}.log")
                log(a.work, "perf " + key)

                def sample(pid, seconds):
                    if seconds > 60 and len(memory) < 30:
                        value = footprint_mb(pid)
                        if value:
                            memory.append(value)

                code, why, seconds = watched(a, command, path, 25, environment(a), sample)
                if why and not why.startswith(("over", "nothing")):
                    raise SystemExit("stopped: " + why)
                broken = missing_packages(path)
                if broken:
                    log(a.work, f"perf: PACKAGES NOT AVAILABLE: {', '.join(sorted(broken))}; log {path}")
                    raise SystemExit("packages not available: " + ", ".join(sorted(broken)))
                # The log names the file: the editor's -game mode writes it to the user's library, not into the project.
                with open(path, errors="replace") as f:
                    written = re.search(r"Writing CSV to file : \S.*?/(Profile\([^)]*\)\.csv)", f.read())
                library = os.path.expanduser("~/Library/Application Support/Epic/UnrealEngine/5.8/Saved/Profiling/CSV")
                new = [os.path.join(d, written[1]) for d in (profiles, library) if written and os.path.exists(os.path.join(d, written[1]))]
                entry = {"exit": code, "ended": why, "seconds": round(seconds), "footprint_mb": max(memory) if memory else None, "log": path}
                if new:
                    entry.update(perf_numbers(read_csv_profile(new[-1])), csv=new[-1])
                with open(path, errors="replace") as f:
                    said = re.findall(r'r\.ScreenPercentage = "([^"]*)"', f.read())
                entry["screen_percentage_cvar"] = said[-1] if said else None
                results[key] = entry
                C.write_json(saved, results)
                log(a.work, f"  frame {entry.get('FrameTime_ms')} ms, GPU {entry.get('GPUTime_ms')} ms, footprint {entry['footprint_mb']} MB")
    C.write_json(os.path.join(a.work, "cache_sizes.json"), cache_sizes(a.work))


# ---------------------------------------------------------------- main

def evaluation(a, only_check=False):
    python = os.environ.get("AETHER_GATE_PYTHON", "/Applications/Blender.app/Contents/Resources/5.2/python/bin/python3.13")
    command = [python if os.path.exists(python) else sys.executable, os.path.join(HERE, "evaluate.py"), "--work", a.work,
               "--gate-dir", a.gate_dir, "--aether-dir", a.aether_dir or os.path.join(a.work, "aether")]
    if a.truth_dir:
        command += ["--truth-dir", a.truth_dir]
    if a.film:
        command += ["--film", a.film]
    return subprocess.run(command + (["--check"] if only_check else []), timeout=3600).returncode


def main():
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))  # so that the editor is ended too, not left behind
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("phase", nargs="?", default="all", choices=["all", "prepare", "a", "b", "check", "render", "perf", "evaluate"])
    p.add_argument("--work", default=C.WORK, help="default: $AETHER_BENCH_WORK, else build/unreal in the repository")
    p.add_argument("--village", help=C.VILLAGE_HELP)
    p.add_argument("--gate-dir", default=os.path.join(os.path.dirname(HERE), "gate"))
    p.add_argument("--aether-dir", help="Aether's pictures (aether.py); default <work>/aether")
    p.add_argument("--truth-dir", help=C.TRUTH_HELP)
    p.add_argument("--film", help="for the video: see evaluate.py")
    p.add_argument("--unreal", default=UNREAL)
    p.add_argument("--restarts", type=int, default=3)
    p.add_argument("--session-minutes", type=int, default=600)
    p.add_argument("--min-free-gb", type=float, default=C.MIN_FREE_GB)
    p.add_argument("--max-swap-gb", type=float, default=8.0, help="stop when swap grows by more than this")
    p.add_argument("--less", action="store_true", help="leave out second sizes, evening and night of the further cameras, software Lumen of the path")
    p.add_argument("--accept-check", action="store_true", help="render even if the scene check fails")
    a = p.parse_args()
    if a.phase != "evaluate" and not a.village:
        p.error("--village is needed: the " + C.VILLAGE_HELP + "; it is not in the repository")
    if a.phase in ("all", "a", "b", "check", "evaluate") and not a.truth_dir:
        p.error("--truth-dir is needed: the " + C.TRUTH_HELP)
    a.work = os.path.abspath(a.work)
    os.makedirs(a.work, exist_ok=True)
    if a.phase == "evaluate":
        return evaluation(a)
    project = prepare(a)
    if a.phase == "prepare":
        return 0
    if not os.path.exists(a.unreal):
        p.error("no editor at " + a.unreal)
    if os.path.exists(os.path.join(a.work, "STOP")):
        p.error("remove " + os.path.join(a.work, "STOP") + " first")
    if C.free_gb(a.work) < a.min_free_gb:
        p.error(f"only {C.free_gb(a.work):.1f} GB free")
    if a.phase == "a":
        complete = editor_session(a, project, "check")
        if evaluation(a, only_check=True) != 0 or not complete:
            log(a.work, f"SCENE CHECK did not pass (see {os.path.join(a.work, 'report', 'check.md')}); the stills are rendered anyway")
        else:
            log(a.work, "scene check passed")
        complete = editor_session(a, project, "a") and complete
        evaluation(a)
        log(a.work, f"SESSION A ENDED, {'all steps done' if complete else 'some steps failed: see state.json'}")
        return 0 if complete else 1
    session_b = a.phase == "b"
    if session_b:
        a.phase = "all"
    if a.phase in ("all", "check"):
        complete = editor_session(a, project, "check")
        code = evaluation(a, only_check=True)
        if code != 0 or not complete:
            log(a.work, f"SCENE CHECK did not pass (see {os.path.join(a.work, 'report', 'check.md')})")
            reason = os.path.join(a.work, "ACCEPTED.txt")  # why the difference does not matter, written by a person or the lead
            if os.path.exists(reason):
                a.accept_check = True
                log(a.work, "accepted: " + open(reason).read().strip())
            if not a.accept_check:
                log(a.work, "not rendering. Read the check, then start again with --accept-check if the difference is understood")
                return 2
        else:
            log(a.work, "scene check passed")
    if a.phase in ("all", "render"):
        editor_session(a, project, "render")
        evaluation(a)
    if a.phase in ("all", "perf"):
        perf(a, project)
        evaluation(a)
    if session_b:
        log(a.work, "SESSION B ENDED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
