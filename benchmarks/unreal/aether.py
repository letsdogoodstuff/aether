#!/usr/bin/env python3
"""Aether's side of the comparison: the same views from the same files (pictures for numbers and for the eye), the same
three motion tests, and frame times. Needs a built engine (and, for --live, its build folder). Every GPU step runs under
tools/heavy.sh; what is done is kept.

    python3 benchmarks/unreal/aether.py --aether build/release/bin/aether --village DIR

--village-project: a folder with village_day.scene, village_evening.scene, village_night.scene (and their models), as
Aether draws what village_<time>.json says."""
import argparse
import glob
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, HERE)
import common as C  # noqa: E402
timed = None  # the gate's: a time limit that ends the whole process group

STILL = [("stage3", "main"), ("stage3", "room_b"), ("stage3_overlap", "main"), ("stage3_sealed", "main"),
         ("village_day", None), ("village_evening", None), ("village_night", None)]


def find_root(binary):
    """The checkout or copy the binary was built in."""
    folder = os.path.dirname(os.path.abspath(binary))
    while folder != "/" and not os.path.exists(os.path.join(folder, "tools", "heavy.sh")):
        folder = os.path.dirname(folder)
    if folder == "/":
        raise SystemExit("no tools/heavy.sh above " + binary)
    return folder


TURN = 170  # seconds under the lock at most
# A rehearsal runs every step once and small, to see that each table, sheet and the video comes out. Its numbers mean nothing.
REHEARSAL = bool(os.environ.get("AETHER_REHEARSAL"))
PATH_SECONDS, PATH_PARTS = (2.0, 1) if REHEARSAL else (2.5, 4)


def finished(t):
    return os.path.exists(t["done"]) and os.path.getmtime(t["done"]) > os.path.getmtime(t["newer_than"])


def take_turn(path):
    """Inside the lock: the tasks that are left, in order, as long as the next one is expected to fit."""
    global timed
    import timed as timed_
    timed = timed_
    tasks = C.read_json(path)
    failed_path = path + ".failed"
    failed = C.read_json(failed_path) if os.path.exists(failed_path) else {}
    began, ran = time.time(), 0
    for t in tasks:
        if finished(t) or t["label"] in failed:
            continue
        used = time.time() - began
        if ran and used + t["seconds"] > TURN:
            break
        print(f"[{t['label']}] starts {used:.0f} s into the turn", flush=True)
        code = timed.run(t["command"], max(TURN - used, 30) if ran else TURN, cwd=t["cwd"])[0]
        ran += 1
        print(f"[{t['label']}] exit {code} after {time.time() - began - used:.0f} s", flush=True)
        if code == 0 and t.get("touch", True):
            open(t["done"], "a").close()
            os.utime(t["done"])
        elif code:
            # Cut off by the turn's end after other work: it gets a turn of its own next.
            if not (code == 124 and ran > 1):
                failed[t["label"]] = f"exit {code}"
                C.write_json(failed_path, failed)
            break


def gone(pid):
    """Waits until the engine that was told to end has ended: stop() does not."""
    for i in range(200):
        try:
            os.kill(pid, 0)
        except (ProcessLookupError, TypeError):
            return
        if i == 150:
            os.kill(pid, signal.SIGKILL)
        time.sleep(0.1)


def session(job_path):
    """Inside the lock: one engine process for one scene's still views (and the village path)."""
    job = C.read_json(job_path)
    sys.path.insert(0, os.path.join(job["root"], "tests", "render"))
    sys.path.insert(1, job["gate_dir"])
    import engine_step  # the gate's: a client with time limits, and the import by command
    client = engine_step.Client(job["aether"], job["project"])
    doc = C.read_json(job["doc"])
    result = {}
    try:
        if job.get("load"):
            client.command("scene.load", path=job["load"], discard=True)
        else:
            engine_step.load(client, {"project": job["project"], "glb": job["glb"], "scene": job["doc"]})
            client.command("scene.save", path="compare.scene", overwrite=True)
        known = client.command("render.settings")[0]
        # The lens and the grading are off, the air is on: both engines give every new scene its haze.
        plain = {k: 0 for k in ("bloom", "local_exposure", "exposure_compensation", "vignette") if k in known}
        computed = doc.get("sky", {}).get("type") == "atmosphere"

        def take_away(*what):
            """Clouds, haze: what Unreal's level for the same picture has not. The air of the computed sky stays, as there."""
            if not computed:
                return
            find = lambda kind: [e["path"] for e in client.command("scene.query", **{"with": [kind]}, fields=["path"])[0]["entities"]]
            sky = (find("SkyLight") or find("DirectionalLight"))[0]
            for thing in what:
                if thing == "clouds":
                    client.command("entity.patch", entity=sky, patch={"SkyLight": {"cloud_cover": 0}})
                else:  # a HeightFog takes the place of the haze that a new scene has; without density it is none
                    for entity in find("HeightFog") or [sky]:
                        client.command("entity.patch", entity=entity, patch={"HeightFog": {"density": 0}})

        # Beside Unreal's levels: as shipped, all there is; for the numbers, no clouds; with the same sun, neither clouds nor haze.
        lacks = lambda shot: ("clouds", "haze") if shot.get("same_light") else () if shot.get("look") else ("clouds",)
        gone_already = ()
        for shot in sorted(job["shots"], key=lambda s: len(lacks(s))):
            cam = next(c for c in doc["cameras"] if c["name"] == shot["camera"])
            look = shot.get("look", False)
            if lacks(shot) != gone_already:
                gone_already = lacks(shot)
                take_away(*gone_already)
            record, warnings = client.command(
                "capture", view={"position": cam["position"], "look_at": cam["target"], "fov_y": {"deg": cam["vfov_deg"]}},
                width=shot["size"][0], height=shot["size"][1], frames=4 if REHEARSAL else shot.get("frames", 64), exposure="auto" if look or cam.get("ev100") is None else cam["ev100"],
                buffers=shot["buffers"], settings=dict({"mode": "radiance"}, **({} if look else plain)), name=shot["name"], exr=not look)
            result[shot["name"]] = {i["buffer"]: i.get("exr") or i["path"] for i in record["images"]}
        if job.get("path") is not None:
            take_away("clouds", "haze")  # Unreal's flight is in the level with the same sun
            live = job["path"] == "realtime"  # the whole path in one go, for its pictures per second
            first = 0 if live else job["path"] * PATH_SECONDS
            length = PATH_PARTS * PATH_SECONDS if live else PATH_SECONDS
            keys = [k for k in doc["path"] if first - 1e-3 <= k["t"] <= first + length + 1e-3]
            keys = [{"time": round(k["t"] - first, 4), "position": k["position"], "look_at": k["target"]} for k in keys[::6]]
            view = {"position": keys[0]["position"], "look_at": keys[0]["look_at"], "fov_y": {"deg": doc["path_vfov_deg"]}}
            how = dict(fps=60, realtime=True) if live else dict(fps=30, realtime=False, frames=4 if REHEARSAL else 16, format="png")
            args = dict(view=view, path=keys, width=1920, height=1080, seconds=length, settings={"mode": "radiance"}, name=f"path_{job['path']}", **how)
            # An offline part takes longer than the engine's 60 s for a command, and only the command line can ask for more.
            done = subprocess.run([job["aether"], "call", "capture.video", json.dumps(args), "--socket", os.path.join(client.folder.name, "s"),
                                   "--timeout-ms", "160000"], capture_output=True, text=True, timeout=165)
            answer = json.loads(done.stdout) if done.stdout.strip() else {}
            if not answer.get("ok"):
                raise SystemExit(f"capture.video: {done.stdout[:1000]} {done.stderr[:500]}")
            record = answer["result"]
            if live:
                result["path_realtime"] = record
            else:
                result["path_frames"] = record["path"]
    finally:
        engine = client.engine
        client.stop()
        gone(engine)  # the next session may open the same project
    C.write_json(job["result"], result)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--session":
        return session(sys.argv[2])
    if len(sys.argv) == 3 and sys.argv[1] == "--turn":
        sys.path.insert(1, os.path.join(os.path.dirname(HERE), "gate"))
        return take_turn(sys.argv[2])
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--aether", required=True)
    p.add_argument("--work", default=C.WORK, help="default: $AETHER_BENCH_WORK, else build/unreal in the repository")
    p.add_argument("--village", help=C.VILLAGE_HELP)
    p.add_argument("--village-project", help="default: <village>/proj")
    beside = os.path.join(os.path.dirname(HERE), "gate")
    p.add_argument("--gate-dir", default=beside)
    p.add_argument("--skip", default="", help="of stills,motion,path,frames")
    p.add_argument("--no-first", action="store_true", help="wait in the usual queue instead of AETHER_HEAVY_FIRST=1")
    p.add_argument("--scenes", default="", help="stills only of scenes that begin like one of these (comma separated); default all")
    p.add_argument("--frame-views", default="village_day,stage3,village_night", help="views whose frame times are taken")
    p.add_argument("--frame-sizes", default="native,upscaled")
    p.add_argument("--repeats", type=int, default=1, help="runs of each stage3 still job, each in a new engine process")
    p.add_argument("--refs", help="folder of path tracer images as the gate keeps them (<name>.exr, .json): a second half of each is made")
    p.add_argument("--dry", action="store_true", help="write the job files and say what would run; nothing is started")
    a = p.parse_args()
    if not a.village:
        p.error("--village is needed: the " + C.VILLAGE_HELP + "; it is not in the repository")
    a.village_project = a.village_project or os.path.join(a.village, "proj")
    a.work, a.aether = os.path.abspath(a.work), os.path.abspath(a.aether)
    root = find_root(a.aether)
    out = os.path.join(a.work, "aether")
    os.makedirs(out, exist_ok=True)
    skip = a.skip.split(",")
    manifest_path = os.path.join(out, "manifest.json")
    manifest = C.read_json(manifest_path) if os.path.exists(manifest_path) else {"views": {}}
    manifest.update(failed=[], aether=a.aether)  # views of an earlier start stay: a later one may make only some again

    tasks = []

    def task(label, command, seconds, done, cwd=None):
        """seconds: how long it is expected to take; done: the file that says it was done with this binary."""
        tasks.append({"label": label, "command": command, "seconds": seconds, "done": done, "cwd": cwd, "newer_than": a.aether})

    def turns():
        # Its own quick check: a turn over an empty list, without the lock, so that a slip in it shows now and not after
        # the wait.
        empty = os.path.join(out, "tasks_check.json")
        C.write_json(empty, [])
        subprocess.run([sys.executable, os.path.abspath(__file__), "--turn", empty], check=True, timeout=120)
        path = os.path.join(out, "tasks.json")

        def rank(t):
            label = t["label"]
            if "gate_live" in label or label == "aether stage3":  # motion loads the scene that this one saves
                return 0
            if label == "motion":
                return 0.5
            if label.startswith("aether stage3"):  # the repeats too
                return 1
            if label.startswith("speed_") or label == "aether path realtime":
                return 2
            if label.startswith("ref "):
                return 2.5  # after the frame times
            return 4 if label.startswith("aether path") else 3
        tasks.sort(key=rank)  # stable: within a rank the order they were made in
        C.write_json(path, tasks)
        if os.path.exists(path + ".failed"):
            os.remove(path + ".failed")  # each start tries again what failed
        if a.dry:
            for t in tasks:
                print(f"[{t['label']}] about {t['seconds']} s:", " ".join(t["command"]))
            return
        environment = dict(os.environ, **({} if a.no_first else {"AETHER_HEAVY_FIRST": "1"}))
        while any(not finished(t) and t["label"] not in failed() for t in tasks):
            left = len([t for t in tasks if not finished(t) and t["label"] not in failed()])
            print(f"waiting for a turn; {left} of {len(tasks)} tasks left", flush=True)
            code = subprocess.run([os.path.join(root, "tools", "heavy.sh"), sys.executable, os.path.abspath(__file__), "--turn", path],
                                  env=environment, timeout=14 * 3600).returncode  # an Unreal session may hold the lock for hours
            if code:
                raise SystemExit(f"the turn ended with {code}")

    def failed():
        path = os.path.join(out, "tasks.json.failed")
        return C.read_json(path) if os.path.exists(path) else {}

    sys.path.insert(1, a.gate_dir)
    import gate_scene
    def own_copy(name, project):
        """The village's project, copied: captures and caches are written beside a scene."""
        mine = os.path.join(out, "project_" + name)
        shutil.copytree(project, mine, dirs_exist_ok=True, ignore=shutil.ignore_patterns(".aether"))
        return mine

    scenes = {}
    for name in ("stage3", "stage3_overlap", "stage3_sealed"):
        paths = gate_scene.prepare(name, os.path.join(out, "scenes"))
        scenes[name] = {"doc": paths["static"], "glb": paths["glb"], "project": os.path.join(out, "project_" + name)}
    for when in ("day", "evening", "night"):
        doc = os.path.join(a.village, f"village_{when}.json")
        if os.path.exists(doc) and os.path.exists(os.path.join(a.village_project, f"village_{when}.scene")):
            scenes["village_" + when] = {"doc": doc, "load": f"village_{when}.scene", "project": own_copy("village_" + when, a.village_project)}
    starter, starter_project = os.path.join(a.village, "starter_day.json"), os.path.join(a.village, "proj_starter")
    if os.path.exists(starter) and os.path.exists(os.path.join(starter_project, "starter_day.scene")):
        scenes["starter"] = {"doc": starter, "load": "starter_day.scene", "project": own_copy("starter", starter_project)}

    stills = []
    for name, scene in scenes.items():
        if "stills" in skip:
            break
        if a.scenes and not name.startswith(tuple(a.scenes.split(","))):
            continue
        os.makedirs(scene["project"], exist_ok=True)
        every = [c["name"] for c in C.read_json(scene["doc"])["cameras"]]
        cameras = [c or every[0] for s, c in STILL if s == name] or every[:1]
        others = every[1:] if name.startswith("village") else []
        shots = []
        for camera in cameras:
            shots += [{"name": f"flat720_{camera}", "camera": camera, "size": [1280, 720], "buffers": ["final", "hdr", "depth", "normal", "albedo", "direct", "indirect"]},
                      {"name": f"flat1080_{camera}", "camera": camera, "size": [1920, 1080], "buffers": ["hdr"]},
                      {"name": f"look_{camera}", "camera": camera, "size": [1920, 1080], "buffers": ["final"], "look": True}]
        shots += [{"name": f"look_{camera}", "camera": camera, "size": [1920, 1080], "buffers": ["final"], "look": True} for camera in others]
        if C.read_json(scene["doc"]).get("sky", {}).get("type") == "atmosphere":  # else there is neither haze nor cloud to take away
            shots += [dict(s, name="same_light_" + s["camera"], same_light=True) for s in shots if s.get("look")]
        job = dict(scene, aether=a.aether, root=root, gate_dir=a.gate_dir, shots=shots, result=os.path.join(out, name + ".result.json"))
        job_path = os.path.join(out, name + ".job.json")
        C.write_json(job_path, job)
        task("aether " + name, [sys.executable, os.path.abspath(__file__), "--session", job_path], 45, job["result"])
        stills.append((name, cameras, others, job["result"]))
        for k in range(1, a.repeats if name.startswith("stage3") and "sealed" not in name else 1):
            again = dict(job, shots=[dict(s, name=f"{s['name']}_r{k}") for s in shots], result=os.path.join(out, f"{name}.r{k}.result.json"))
            again_path = os.path.join(out, f"{name}.r{k}.job.json")
            C.write_json(again_path, again)
            task(f"aether {name} run {k}", [sys.executable, os.path.abspath(__file__), "--session", again_path], 45, again["result"])
    parts = []
    if "path" not in skip and "village_day" in scenes:
        for n in range(PATH_PARTS):
            job = dict(scenes["village_day"], aether=a.aether, root=root, gate_dir=a.gate_dir, shots=[], path=n,
                       result=os.path.join(out, f"path{n}.result.json"))
            job_path = os.path.join(out, f"path{n}.job.json")
            C.write_json(job_path, job)
            task(f"aether path {n}", [sys.executable, os.path.abspath(__file__), "--session", job_path], 90, job["result"])
            parts.append(job["result"])
        job = dict(scenes["village_day"], aether=a.aether, root=root, gate_dir=a.gate_dir, shots=[], path="realtime",
                   result=os.path.join(out, "path_realtime.result.json"))
        job_path = os.path.join(out, "path_realtime.job.json")
        C.write_json(job_path, job)
        task("aether path realtime", [sys.executable, os.path.abspath(__file__), "--session", job_path], 60, job["result"])
    C.write_json(manifest_path, manifest)

    if "motion" not in skip or "frames" not in skip:
        import json
        import live
        program = os.path.join(out, "gate_live", "gate_live")
        if not a.dry:
            build = os.path.dirname(os.path.dirname(a.aether))
            os.makedirs(os.path.dirname(program), exist_ok=True)
            compile_line, link_line, program = live.rewrite(*live.build_commands(build), os.path.join(a.gate_dir, "live.cpp"), os.path.dirname(program))
            # live.cpp uses the platform layer, which the build's template line does not name
            compile_line = list(compile_line) + ["-I" + os.path.join(root, "engine", "platform", "include")]
            task("compile gate_live", list(compile_line), 60, os.path.join(out, "gate_live.compiled"), build)
            task("link gate_live", list(link_line), 30, program, build)
            tasks[-1]["touch"] = False
        setup = [{"cmd": "scene.load", "args": {"path": "compare.scene", "discard": True}}]

        def gate_live(label, scene, extra, seconds):
            job = dict(extra, project=scenes[scene]["project"], setup=setup if "load" not in scenes[scene] else
                       [{"cmd": "scene.load", "args": {"path": scenes[scene]["load"], "discard": True}}], out=os.path.join(out, label), limit=TURN - 10)
            path = os.path.join(out, label + ".job.json")
            with open(path, "w") as f:
                json.dump(job, f, indent=1)
            task(label, [program, path], seconds, os.path.join(out, label + ".done"))

        doc = C.read_json(scenes["stage3"]["doc"])
        cam = next(c for c in doc["cameras"] if c["name"] == "main")
        pose = {"position": cam["position"], "look_at": cam["target"], "fov_y": cam["vfov_deg"]}
        if "motion" not in skip:
            lumens = next(o["set"]["PointLight"]["lumens"] for o in gate_scene.light_operations(doc) if o["path"] == "/light_lamp")
            common = {"camera": pose, "ev100": live.SWITCH_EV100, "settings": {"mode": "radiance"}}
            settle = 256
            after = [dict(common, name="switch", pictures=settle + C.SWITCH_AFTER, blocks=[settle - 1, settle + C.SWITCH_AFTER],
                          before=live.lamp(lumens), events=[{"at": settle, "ops": live.lamp(0)}], after=live.lamp(lumens)),
                     dict(common, name="flicker", pictures=settle + C.FLICKER_FRAMES, whole=[settle, settle + C.FLICKER_FRAMES])]
            gate_live("motion", "stage3", {"width": 1280, "height": 720, "runs": after}, 60)
            manifest["switch"] = {"stem": os.path.join(out, "motion.switch"), "settle": settle}
            manifest["flicker"] = {"stem": os.path.join(out, "motion.flicker"), "ev100": live.SWITCH_EV100}
        if "frames" not in skip:
            # The views of Unreal's speed runs, under its conditions: 1920x1080, nothing paces the frames, about 70 s,
            # median of the last 600 frames, footprint from 60 s on. Unreal's camera rests; ours rests and turns.
            manifest["frames"] = {}
            for name, camera in (("village_day", None), ("stage3", "main"), ("village_night", None)):
                if name not in scenes or name not in a.frame_views.split(","):
                    continue
                doc = C.read_json(scenes[name]["doc"])
                cam = next(c for c in doc["cameras"] if camera in (None, c["name"]))
                for motion, turn in (("rest", 0.0),) if REHEARSAL else (("rest", 0.0), ("moving", 6.0)):
                    for size, scale in [s for s in (("native", 1.0), ("upscaled", live.UPSCALED)) if s[0] in a.frame_sizes.split(",")]:
                        extra = {"width": 1920, "height": 1080, "camera": {"position": cam["position"], "look_at": cam["target"], "fov_y": cam["vfov_deg"]},
                                 "free": [{"mode": "radiance", "resolution_scale": scale, "ev100": cam.get("ev100") or 10, "warm": 3, "seconds": 7 if REHEARSAL else 67, "turn": turn}]}
                        label = f"speed_{name}_{cam['name']}_{motion}_{size}"
                        gate_live(label, name, extra, 85)
                        manifest["frames"][f"{name}-{cam['name']}-{motion}-{size}"] = os.path.join(out, label + ".free.json")
    if a.refs:
        # A second, independent half of each path tracer image (same sample count, another seed): with two halves the
        # reference's noise can be taken out of the squared error (noise.py). Kept in <work>/refs.
        mine = os.path.join(a.work, "refs")
        os.makedirs(mine, exist_ok=True)
        go_on = [sys.executable, "-c", "import subprocess,sys; c=subprocess.run(sys.argv[1:]).returncode; sys.exit(0 if c in (0,3) else c)"]
        for record in sorted(glob.glob(os.path.join(a.refs, "*.json"))):
            stem = os.path.basename(record)[:-5]
            made = C.read_json(record)
            words = made["command"].split()
            words[2] = os.path.join(mine, stem + ".half.exr")
            words[words.index("--samples") + 1] = re.search(r": (\d+) of", made["tool"])[1]
            words[words.index("--seconds") + 1] = "150"
            task("ref half " + stem, words + ["--seed", "7"], 80, os.path.join(mine, stem + ".half.done"))  # the gate's own: the default seed, 1
    turns()
    for name, cameras, others, path in stills:
        if os.path.exists(path):
            result = C.read_json(path)
            as_unreal = lambda camera: {"same_light": result[f"same_light_{camera}"]["final"]} if f"same_light_{camera}" in result else {}
            for camera in cameras:
                manifest["views"][f"{name}-{camera}"] = {"flat720": result[f"flat720_{camera}"], "flat1080": result[f"flat1080_{camera}"],
                                                         "look": result[f"look_{camera}"]["final"], **as_unreal(camera)}
            for camera in others:
                manifest["views"][f"{name}-{camera}"] = {"look": result[f"look_{camera}"]["final"], **as_unreal(camera)}
    if parts and all(os.path.exists(x) for x in parts):
        joined = os.path.join(out, "path_frames")
        os.makedirs(joined, exist_ok=True)
        frames = [f for x in parts for f in sorted(glob.glob(os.path.join(C.read_json(x)["path_frames"], "*.png")))]
        for i, f in enumerate(frames):
            shutil.copyfile(f, os.path.join(joined, f"{i:04d}.png"))
        manifest["path_frames"] = joined
    manifest["failed"] = [f"{k}: {v}" for k, v in failed().items()]
    C.write_json(manifest_path, manifest)
    print("aether side:", len(manifest["views"]), "views; failed:", manifest["failed"] or "none")
    return 1 if manifest["failed"] else 0


if __name__ == "__main__":
    sys.exit(main())
