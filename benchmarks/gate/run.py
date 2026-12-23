#!/usr/bin/env python3
"""Measures the Stage 3 gate (docs/architecture/radiance.md) and writes the report.

    python3 benchmarks/gate/run.py --aether build/release/bin/aether [--rows gi_time,leak] [--commit HASH]
    python3 benchmarks/gate/run.py --self-check          no GPU

Everything on the GPU runs under tools/heavy.sh, one short command per hold, with a time limit.
"""
import argparse
import fcntl
import hashlib
import json
import os
import platform
import shutil
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.dont_write_bytecode = True
BLENDER_PYTHON = "/Applications/Blender.app/Contents/Resources/5.2/python/bin/python3.13"
try:
    import numpy  # noqa: F401
    import OpenImageIO  # noqa: F401
except ImportError:  # the system's Python has neither; Blender's has both
    python = os.environ.get("AETHER_GATE_PYTHON", BLENDER_PYTHON)
    if __name__ == "__main__" and os.path.exists(python) and os.path.realpath(sys.executable) != os.path.realpath(python):
        os.execv(python, [python, os.path.abspath(__file__)] + sys.argv[1:])
    raise

sys.path.insert(0, HERE)
sys.path.insert(1, os.path.join(os.path.dirname(HERE), "compare"))
import gate_scene  # noqa: E402
import limits as L  # noqa: E402
import measure as T  # noqa: E402
import pictures  # noqa: E402
import rows as R  # noqa: E402
import timed  # noqa: E402

WIDTH, HEIGHT = 1280, 720
# Every 8th frame is timed alone. A window of 72 frames (after the capture's 64 unaveraged ones) is about half a second:
# 36 windows give 324 samples. A run that is not steady is repeated, up to TIMING_RUNS times.
WINDOWS, WINDOW_FRAMES, LONG_FRAMES, TIMING_RUNS = 36, 72, 800, 3
SWITCH_ARGS = ["--frames", str(gate_scene.SWITCH_FRAMES), "--react", str(gate_scene.SWITCH_FRAME)]
FLICKER_FRAMES = 184  # the last 120 are measured
SHORT_FRAMES = 32  # the wall clock of a frame: (time of a long capture - of this one) / difference of their frames
# The sealed room with its door pushed aside, then away: the door node holds world coordinates, so these are offsets.
CONTROLS = {"10 cm slit": {"door": [0, 0, 0.1]}, "door away": {"door": [0, -20, 0]}}
NEEDS = {  # row -> what must be collected
    "gi_time": {"timing"}, "ray_rate": {"bench"}, "indirect": {"images", "truth"}, "regions": {"images", "truth"},
    "leak": {"leak"}, "switch": {"switch"}, "flicker": {"flicker"}}
LIT_VIEWS = ("stage3/main", "stage3/room_b", "stage3_overlap/main")
TIMED_VIEWS = LIT_VIEWS
SEALED_VIEW = "stage3_sealed/main"
log_lines = []


def log(line):
    print(line, flush=True)
    log_lines.append(line)


def heavy(command, limit, label, ok=(0,), watch=None):
    """One command under the machine-wide lock. The limit starts when the lock is ours."""
    full = [os.path.join(ROOT, "tools", "heavy.sh"), sys.executable, os.path.join(HERE, "timed.py"), str(limit)]
    full += ([watch[0], watch[1]] if watch else []) + command
    started = time.time()
    code, out, _ = timed.run(full, 4 * 3600, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    out = out or ""
    shown = " ".join(c.replace(ROOT + os.sep, "") for c in command)
    log(f"[{label}] exit {code}, {time.time() - started:.0f} s with waiting: {shown}")
    if code not in ok:
        raise RuntimeError(f"{label}: exit {code}\n{out[-3000:]}")
    return code, out, shown


def traffic_of(out):
    """What the memory traffic watch (tools/memwatch.cpp) said about a run: "quiet", "disturbed", "no verdict" or "not
    checked", and its words. The watch beside the program judges only while the GPU worked; heavy.sh's own judges all."""
    for line in out.splitlines():
        if line.startswith("memwatch: ") and line.split()[1].rstrip(",") in ("quiet", "disturbed", "no"):
            word = line.split()[1].rstrip(",")
            return ("no verdict" if word == "no" else word), line
    return "not checked", ""


def overlaps(start, end, intervals):
    """Whether [start, end] (epoch seconds) touches one of "HH:MM:SS-HH:MM:SS,..." on the clock of this machine."""
    for part in filter(None, intervals.split(",")):
        a, b = (sum(int(v) * f for v, f in zip(t.split(":"), (3600, 60, 1))) for t in part.split("-"))
        for day in (-1, 0, 1):
            midnight = time.mktime(time.localtime(end)[:3] + (0, 0, 0, 0, 0, -1)) + day * 86400
            first, last = midnight + a, midnight + b + (86400 if b < a else 0)
            if start <= last and end >= first:
                return True
    return False


def digest(*parts):
    h = hashlib.sha256()
    for part in parts:
        if os.path.isfile(part):
            with open(part, "rb") as f:
                for block in iter(lambda: f.read(1 << 20), b""):
                    h.update(block)
        else:
            h.update(part.encode())
        h.update(b"\0")
    return h.hexdigest()


def tracer_sources():
    """Files whose change changes what the path tracer computes."""
    out = []
    for folder in ("engine/radiance/reference", "shaders/radiance/reference", "shaders/radiance/rt_scene",
                   "tests/radiance/reference"):
        for base, _, names in os.walk(os.path.join(ROOT, folder)):
            out += [os.path.join(base, n) for n in names]
    out += [os.path.join(ROOT, "shaders", n) for n in ("brdf.slang", "brdf_table.slang")]
    return sorted(p for p in out if os.path.isfile(p))


class Gate:
    def __init__(self, args):
        self.a = args
        self.out = os.path.abspath(args.out)
        self.work = os.path.join(self.out, "work")
        self.cache = os.path.abspath(args.cache or os.path.join(self.out, "references"))
        for d in (self.work, self.cache):
            os.makedirs(d, exist_ok=True)
        self.commands = {}  # what -> command line, for the report
        self.data = {"cameras": {}, "regions": {}, "timing": {}, "images": {}, "truth": {}, "lab": {}}
        self.losses = []
        self.imports = {}
        self.paths = {}
        self.errors = []
        self.truth_info = {}

    def prepare(self):
        for name in ("stage3", "stage3_overlap", "stage3_sealed"):
            paths = gate_scene.prepare(name, os.path.join(self.work, "scenes"))
            self.paths[name] = paths
            doc = json.load(open(paths["static"]))
            for cam in doc["cameras"]:
                view = f"{name}/{cam['name']}"
                self.data["cameras"][view] = cam
                self.data["regions"][view] = [r for r in doc.get("regions", []) if r["camera"] == cam["name"]]
            if name == "stage3":
                sun_sky = doc["sky"]["radiance_nits"]
                self.data["outdoor"] = T.outdoor_nits(doc, sun_sky)
                self.losses = paths["changes"]

    # ------------------------------------------------------------ engine

    def watch(self, label):
        """The watch and its log for a timed run; heavy.sh builds the program beside its lock."""
        program = self.a.memwatch or os.path.join(os.environ.get("TMPDIR", "/tmp"), "aether-memwatch")
        return (program, os.path.join(self.work, f"memwatch_{label}.csv")) if os.access(program, os.X_OK) else None

    def traffic(self, label, out=None):
        """The mark of a timed run, kept so that a later report shows it."""
        saved = os.path.join(self.work, f"traffic_{label}.json")
        if out is not None:
            with open(saved, "w") as f:
                json.dump(traffic_of(out), f)
        if os.path.exists(saved):
            with open(saved) as f:
                return json.load(f)
        return ["not checked", ""]

    def timed_part(self, label, started, ended, timed_from):
        """The mark of an engine timing session, judged from the first timed capture on."""
        log_file = os.path.join(self.work, f"memwatch_{label}.csv")
        if not os.path.exists(log_file):
            return self.traffic(label)
        with open(log_file) as f:
            rows = [(float(v[0]), float(v[2]), float(v[3])) for v in (l.split(",") for l in f.read().splitlines()[1:])]
        verdict, count, share = T.judge_traffic(rows, timed_from, ended)
        whole = self.traffic(label)
        return [verdict, f"{verdict} over the timed captures ({share:.0%} of {count} intervals over 8000 MB/s); "
                         f"whole session with loading: {whole[0]}"]

    def engine(self, scene, label, captures, timed_run=False):
        project = os.path.join(self.work, "project_" + scene)
        job = {"aether": os.path.abspath(self.a.aether), "project": project, "glb": self.paths[scene]["glb"],
               "scene": self.paths[scene]["static"], "captures": captures,
               "result": os.path.join(self.work, f"job_{label}.result.json")}
        path = os.path.join(self.work, f"job_{label}.json")
        same = (os.path.exists(path) and os.path.exists(job["result"]) and json.load(open(path)) == job
                and os.path.getmtime(job["result"]) > os.path.getmtime(job["aether"]))
        with open(path, "w") as f:
            json.dump(job, f, indent=1)
        command = [sys.executable, os.path.join(HERE, "engine_step.py"), path]
        if self.a.report_only or (self.a.resume and same):
            shown = " ".join(c.replace(ROOT + os.sep, "") for c in command)
        else:
            if os.path.exists(job["result"]):
                os.remove(job["result"])
            _, out, shown = heavy(command, 300, label, watch=self.watch(label) if timed_run else None)
            if timed_run:
                self.traffic(label, out)
        result = json.load(open(job["result"]))
        self.imports.setdefault(scene, result["import"])
        self.commands[label] = shown
        return result["captures"]

    def images(self, view):
        scene, camera = view.split("/")
        shot = {"camera": camera, "width": WIDTH, "height": HEIGHT, "frames": 64}
        measured = ["hdr", "indirect", "direct", "emissive", "depth", "albedo", "metallic"]
        captures = [dict(shot, name="gate_" + camera, buffers=["final"] + measured),
                    dict(shot, name="look_" + camera, buffers=["final"], exr=False, look=True)]
        if "sealed" in scene:
            captures = captures[:1] + [dict(shot, name=f"control{i}", buffers=["final"] + measured, move=move)
                                       for i, move in enumerate(CONTROLS.values())]
        records = self.engine(scene, f"img_{scene}_{camera}", captures)
        self.data["images"][view] = records[0]
        if "sealed" in scene:
            self.data["controls"] = dict(zip(CONTROLS, records[1:]))
        else:
            look = next(i["path"] for i in records[1]["images"] if i["buffer"] == "final")
            shutil.copyfile(look, os.path.join(self.out, f"{scene}_{camera}_default_look.png"))

    def timing(self):
        for view in TIMED_VIEWS:
            scene, camera = view.split("/")
            shot = {"camera": camera, "width": WIDTH, "height": HEIGHT, "buffers": ["final"], "exr": False}
            frames = [("warm", 8), ("short", SHORT_FRAMES), ("long0", LONG_FRAMES)]
            frames += [(f"window{i:02d}", WINDOW_FRAMES) for i in range(WINDOWS)] + [("long1", LONG_FRAMES)]
            runs = []
            for n in range(1, TIMING_RUNS + 1):
                label = f"time_{scene}_{camera}_run{n}"
                result = os.path.join(self.work, f"job_{label}.result.json")
                if self.a.report_only and not os.path.exists(result):
                    break
                records = self.engine(scene, label, [dict(shot, name=f"time_{camera}_{m}", frames=f) for m, f in frames],
                                      timed_run=True)
                ended = os.path.getmtime(result)
                started = ended - sum(r["total_ms"] for r in records) / 1000 - 5
                traffic = self.timed_part(label, started, ended, ended - sum(r["total_ms"] for r in records[1:]) / 1000 - 0.5)
                runs.append({"short": records[1], "long": [records[2], records[-1]], "windows": records[3:-1],
                             "ended": time.strftime("%H:%M:%S", time.localtime(ended)),
                             "traffic": traffic,
                             "disturbed": overlaps(started, ended, self.a.disturbed) or traffic[0] != "quiet"})
                self.data["timing"][view] = runs
                numbers = T.timing_run(runs[-1])
                log(f"  {view} run {n}: GI half-second medians {min(numbers['windows_ms']):.3f} to {max(numbers['windows_ms']):.3f} ms, "
                    f"walls {', '.join(f'{w:.2f}' for w in numbers['walls_ms'])} ms: {'counts' if numbers['steady'] else 'DROPPED (memory traffic or other load)' if numbers['disturbed'] else 'DROPPED'}")
                if numbers["steady"]:
                    break

    # ------------------------------------------------------------ path tracer

    def truth(self, view):
        """Rendered once per content, in slices of one lock hold each, until the noise is low enough."""
        scene, camera = view.split("/")
        paths = self.paths[scene]
        regions = self.data["regions"][view]
        key = digest(paths["static"], paths["glb"], camera, f"{WIDTH}x{HEIGHT}", "engine model", *tracer_sources())[:16]
        stem = os.path.join(self.cache, f"{scene}_{camera}_{key}")
        exr, info = stem + ".exr", stem + ".json"
        command = [os.path.abspath(self.a.reference_tool), paths["static"], exr, "--camera", camera, "--size", str(WIDTH),
                   str(HEIGHT), "--samples", "65536", "--seconds", str(self.a.slice_seconds)]
        lock = open(stem + ".lock", "w")  # two runs must not write the same image
        fcntl.flock(lock, fcntl.LOCK_EX)
        known = json.load(open(info)) if os.path.exists(info) else None
        if self.a.report_only and not (known and os.path.exists(exr)):
            raise RuntimeError("no path tracer image to reuse")
        if not self.a.report_only and not (known and known["converged"] and os.path.exists(exr)):
            for n in range(1, self.a.max_slices + 1):
                code, out, shown = heavy(command, self.a.slice_seconds + 90, f"reference {view} slice {n}", ok=(0, 3))
                noise = T.noise(T.truth_buffers(exr), regions)
                last = out.strip().splitlines()[-1]
                known = {"noise": noise, "converged": T.converged(noise), "slices_this_run": n, "tool": last,
                         "key": key, "command": shown}
                with open(info, "w") as f:
                    json.dump(known, f, indent=1)
                log(f"  noise: whole {noise['whole']:.3%}, worst region "
                    f"{max(noise['regions'].values(), default=0):.3%} ({last})")
                if known["converged"] or code == 0:
                    break
        self.data["truth"][view] = exr
        self.truth_info[view] = known
        self.commands["truth " + view] = known["command"]

    # ------------------------------------------------------------ lab

    def lab_command(self, scene_file, extra, label, limit, timed_run=False):
        out = os.path.join(self.work, "lab", label)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        command = [os.path.abspath(self.a.lab), scene_file, "--camera", "main", "--size", f"{WIDTH}x{HEIGHT}", "--out", out] + extra
        kept = os.path.exists(out + ".txt") and os.path.getmtime(out + ".txt") > os.path.getmtime(command[0])
        if self.a.report_only or (self.a.resume and kept):
            self.commands["lab " + label] = " ".join(c.replace(ROOT + os.sep, "") for c in command)
            with open(out + ".txt") as f:
                return f.read(), out
        _, text, shown = heavy(command, limit, "lab " + label, watch=self.watch("lab_" + label) if timed_run else None)
        if timed_run:
            self.traffic("lab_" + label, text)
        self.commands["lab " + label] = shown
        with open(out + ".txt", "w") as f:
            f.write(text)
        return text, out

    def bench(self):
        saved = os.path.join(self.work, "lab", "bench_runs.json")
        os.makedirs(os.path.dirname(saved), exist_ok=True)
        runs = []
        if (self.a.report_only or self.a.resume) and os.path.exists(saved):
            with open(saved) as f:
                runs = json.load(f)
        done = self.a.report_only or any(r["traffic"][0] == "quiet" for r in runs)
        resume, self.a.resume = self.a.resume, False
        text = None
        while not done and len(runs) < TIMING_RUNS:
            text = self.lab_command(self.paths["stage3"]["static"], ["--frames", "360", "--bench"], "bench", 90, timed_run=True)[0]
            runs.append({"traffic": self.traffic("lab_bench"), "numbers": T.lab_ray_rate(text), "text": text})
            with open(saved, "w") as f:
                json.dump(runs, f)
            done = runs[-1]["traffic"][0] == "quiet"
        self.a.resume = resume
        if not runs:
            raise RuntimeError("no bench run")
        chosen = next((r for r in runs if r["traffic"][0] == "quiet"), runs[-1])
        self.commands.setdefault("lab bench", "gi_lab stage3.gate.json --camera main --size 1280x720 --frames 360 --bench, under tools/memwatch")
        self.data["lab"].update(bench=chosen["text"], bench_traffic=chosen["traffic"], bench_runs=runs)

    def switch(self):
        self.data["lab"]["switch"] = self.lab_command(self.paths["stage3"]["switch"], SWITCH_ARGS, "switch", 120)[0]

    def flicker(self):
        _, out = self.lab_command(self.paths["stage3"]["static"], ["--frames", str(FLICKER_FRAMES), "--sequence", "1"],
                                  "flicker", 120)
        saved = os.path.join(self.work, "lab", "flicker.json")
        # the frames are hundreds of megabytes: keep the numbers, not them
        if not self.a.report_only and os.path.exists(f"{out}-{FLICKER_FRAMES - 1:04d}.png"):
            frames = [f"{out}-{f:04d}.png" for f in range(FLICKER_FRAMES)]
            with open(saved, "w") as f:
                json.dump(T.flicker(frames), f)
            for f in frames:
                os.remove(f)
        with open(saved) as f:
            self.data["lab"]["flicker_result"] = json.load(f)

    # ------------------------------------------------------------ all

    def collect(self, wanted):
        need = set().union(*(NEEDS[r] for r in wanted))
        steps = []
        if "images" in need:
            steps += [("engine images " + v, lambda v=v: self.images(v)) for v in LIT_VIEWS]
        if "leak" in need:
            steps.append(("engine sealed", lambda: self.images(SEALED_VIEW)))
        if "timing" in need:
            steps.append(("engine timing", self.timing))
        for name, step in (("bench", self.bench), ("switch", self.switch), ("flicker", self.flicker)):
            if name in need:
                steps.append(("lab " + name, step))
        if "truth" in need:
            steps += [("truth " + v, lambda v=v: self.truth(v)) for v in LIT_VIEWS]
        def chain(wanted_steps):
            for name, step in wanted_steps:  # one failure leaves its rows unmeasured, not the whole report
                try:
                    step()
                except (Exception, SystemExit) as error:
                    log(f"FAILED {name}: {str(error)[-1500:]}")
                    self.errors.append({"step": name, "error": str(error)[-1500:]})

        # Pictures, timings and the lab queue for the lock side by side, so at most three of the gate's commands wait at
        # once. The lock still runs one at a time.
        groups = [[s for s in steps if s[0].startswith(("engine images", "engine sealed"))],
                  [s for s in steps if s[0] == "engine timing"],
                  [s for s in steps if s[0].startswith(("lab", "truth"))]]
        threads = [threading.Thread(target=chain, args=(g,), daemon=True) for g in groups]
        try:
            for t in threads:
                t.start()
            for t in threads:
                while t.is_alive():
                    t.join(1)
        except BaseException:
            timed.end_all()
            raise


def machine():
    def ask(*command):
        try:
            return subprocess.run(command, capture_output=True, text=True, timeout=10).stdout.strip()
        except (OSError, subprocess.TimeoutExpired):
            return "?"
    return {"model": ask("sysctl", "-n", "hw.model"), "chip": ask("sysctl", "-n", "machdep.cpu.brand_string"),
            "memory_gb": round(int(ask("sysctl", "-n", "hw.memsize") or 0) / 2 ** 30), "os": "macOS " + platform.mac_ver()[0],
            "power": ask("pmset", "-g", "ps").splitlines()[:1], "thermal": ask("pmset", "-g", "therm"),
            "load": [round(v, 1) for v in os.getloadavg()]}


def commit_of(path):
    r = subprocess.run(["git", "-C", os.path.dirname(os.path.abspath(path)), "rev-parse", "--short", "HEAD"],
                       capture_output=True, text=True, timeout=10)
    return r.stdout.strip() + " (HEAD of the binary's checkout)" if r.returncode == 0 else "unknown"


SETTINGS = {
    "gi_time": f"radiance, bloom and local exposure off, {WINDOWS} windows x {WINDOW_FRAMES} frames, 1 in 8 timed alone; wall clock {SHORT_FRAMES} against {LONG_FRAMES} frames",
    "ray_rate": "lab gi_lab --bench, 360 frames", "indirect": "radiance, EV100 fixed, bloom and local exposure off, 64 frames after 64 warm-up, HDR",
    "regions": "as indirect; relMSE of the HDR buffer", "leak": "as indirect; controls: door 10 cm aside and door away",
    "switch": f"lab gi_lab --react, lamp off at frame {gate_scene.SWITCH_FRAME}",
    "flicker": "lab gi_lab --sequence, static camera, 120 frames"}


def commands_of(key, commands):
    prefix = {"gi_time": ("time_",), "ray_rate": ("lab bench",), "indirect": ("img_stage3_main", "img_stage3_room", "img_stage3_overlap", "truth "),
              "regions": ("img_stage3_main", "img_stage3_room", "img_stage3_overlap", "truth "), "leak": ("img_stage3_sealed",),
              "switch": ("lab switch",), "flicker": ("lab flicker",)}[key]
    return [f"{k}: {v}" for k, v in commands.items() if k.startswith(prefix)]


def write_report(gate, table, wanted, pictures_written, commit, invocation):
    head = ["#", "criterion", "pass", "rethink", "result", "verdict", "measured in", "resolution", "settings", "command", "commit"]
    lines = []
    for n, r in enumerate(table, 1):
        only = f"run.py --aether {gate.a.aether} --rows {r['key']}"
        lines.append([str(n), r["criterion"], r["pass"], r["rethink"], r["result"], r["verdict"], r["measured_in"],
                      f"{WIDTH}x{HEIGHT} native", SETTINGS[r["key"]], only, commit])
    md = ["# Stage 3 gate", "", f"`{invocation}`", "", time.strftime("%Y-%m-%d %H:%M"), "",
          f"Engine and lab: {commit}. Path tracer images: {gate.a.reference_note or 'see Path tracer images below'}.", "",
          "| " + " | ".join(head) + " |", "|" + "---|" * len(head)]
    md += ["| " + " | ".join(line) + " |" for line in lines]
    md += ["", "Rows not asked for: " + (", ".join(k for k in L.TABLE if k not in wanted) or "none"), "", "## Notes", ""]
    md += [f"- **{r['criterion']}**: {r['note']}" for r in table]
    md += ["", "## What the engine could not be given", ""]
    md += [f"- {c['what']}: {c['why']}. " + json.dumps({k: v for k, v in c.items() if k not in ("what", "why")}) for c in gate.losses]
    md += ["- Engine, lab and path tracer are all given the reduced scene, so the errors above do not include these."]
    for scene, info in gate.imports.items():
        md.append(f"- import {scene}: {info.get('triangles')} triangles, {info.get('seconds')} s, warnings {json.dumps(info.get('warnings'))}")
    indirect = next((r for r in table if r["key"] == "indirect"), None)
    if indirect and indirect["detail"].get("views"):
        md += ["", "## Indirect light by view and region", "",
               "| view | region | indirect | whole picture | truth noise |", "|---|---|---|---|---|"]
        for view, v in indirect["detail"]["views"].items():
            md.append(f"| {view} | (all surfaces) | {v['bias']:+.1%} | - | {v['noise']['whole']:.2%} |")
            md += [f"| {view} | {n} | {g['indirect_bias']:+.1%} | {g['total_bias']:+.1%} | {v['noise']['regions'].get(n, 0):.2%} |"
                   for n, g in v["regions"].items()]
        md += ["", "Same scene in engine and path tracer? (99th percentile or bias of the mean)", ""]
        md += [f"- {view}: {json.dumps({k: round(x, 4) if x is not None else None for k, x in v['agreement'].items()})}"
               + (f", indirect without metals {v['bias_without_metals']:+.1%}" if v.get("bias_without_metals") is not None else "")
               for view, v in indirect["detail"]["views"].items()]
    md += ["", "Engine settings as recorded by the capture: " + json.dumps(next((r.get("settings") for r in gate.data["images"].values()), None))]
    md += ["", "The `*_default_look.png` pictures are the engine out of the box (automatic exposure), for people; nothing is measured on them."]
    md += ["", "## Timing runs", "", "Every run is listed, in order; the first steady one counts.", "",
           "| view | run | ended | counts | memory traffic | half-second medians of the GI passes, ms | spread | wall clock of a frame, ms |", "|---|---|---|---|---|---|---|---|"]
    for view, v in next((r for r in table if r["key"] == "gi_time"), {}).get("detail", {}).get("views", {}).items():
        md += [f"| {view} | {n} | {t['ended']} | {'yes' if v['kept'] == n - 1 else 'NO'} | {t['traffic'][1] or t['traffic'][0]}{'; in a stated time of other load' if t['disturbed'] and t['traffic'][0] == 'quiet' else ''} | {' '.join(f'{x:.2f}' for x in t['windows_ms'])} | "
               f"{t['window_spread']:.1%} | {', '.join(f'{w:.2f}' for w in t['walls_ms'])} |" for n, t in enumerate(v["runs"], 1)]
    bench = gate.data["lab"].get("bench_runs", [])
    md += ["", "Lab bench runs (ray rate; no half-second medians exist there):"]
    md += [f"- run {n}: {b['numbers'].get('mrays') or 0:.0f} Mrays/s; {b['traffic'][1] or b['traffic'][0]}" for n, b in enumerate(bench, 1)]
    md += ["", "## Path tracer images", ""]
    md += [f"- {view}: converged {i['converged']}; noise of the mean: whole {i['noise']['whole']:.3%}, worst region "
           f"{max(i['noise']['regions'].values(), default=0):.3%}; {i['tool']}" for view, i in gate.truth_info.items()]
    md += ["", "## Pictures", ""] + [f"- {os.path.relpath(p, gate.out)}" for p in pictures_written]
    md += ["", "## Commands", ""]
    for r in table:
        md += [f"- {r['criterion']}"] + [f"  - {c}" for c in commands_of(r["key"], gate.commands)]
    if gate.errors:
        md += ["", "## Steps that failed", ""] + [f"- {e['step']}: {e['error']}" for e in gate.errors]
    md += ["", "## Machine", "", "```", json.dumps(gate.machine, indent=1), "```"]
    with open(os.path.join(gate.out, "report.md"), "w") as f:
        f.write("\n".join(md) + "\n")
    with open(os.path.join(gate.out, "report.json"), "w") as f:
        json.dump({"invocation": invocation, "commit": commit, "resolution": [WIDTH, HEIGHT], "rows": table,
                   "losses": gate.losses, "imports": gate.imports, "references": gate.truth_info, "commands": gate.commands,
                   "errors": gate.errors, "machine": gate.machine, "binaries": gate.binaries}, f, indent=1, default=str)
    print()
    print(f"{'criterion':<48} {'result':<44} {'verdict':<13} in")
    for r in table:
        print(f"{r['criterion']:<48} {r['result']:<44} {r['verdict']:<13} {r['measured_in']}")
    print(f"\ncommit {commit}, {WIDTH}x{HEIGHT} native, report: {os.path.join(gate.out, 'report.md')}")


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--aether", help="the engine binary")
    p.add_argument("--lab", help="gi_lab; default: found beside --aether's build folder")
    p.add_argument("--reference-tool", help="reference_render; default: found the same way")
    p.add_argument("--rows", default=",".join(L.TABLE), help="of " + ",".join(L.TABLE))
    p.add_argument("--out", default=os.path.join(ROOT, "benchmarks", "out", "gate"))
    p.add_argument("--cache", help="folder of path tracer images; default <out>/references")
    p.add_argument("--commit", help="what the binaries were built from, if their folder is no checkout")
    p.add_argument("--slice-seconds", type=int, default=40)
    p.add_argument("--max-slices", type=int, default=40)
    p.add_argument("--self-check", action="store_true")
    p.add_argument("--memwatch", help="the memory traffic watch; default: the one heavy.sh builds")
    p.add_argument("--reference-note", default="", help="when and from what commit the path tracer images come")
    p.add_argument("--disturbed", default="", help="times of known other load, HH:MM:SS-HH:MM:SS,...: such runs do not count")
    p.add_argument("--resume", action="store_true", help="keep the engine sessions already done with this binary and these jobs")
    p.add_argument("--report-only", action="store_true", help="no GPU: the report again from what --out holds")
    a = p.parse_args()
    if a.self_check:
        import selfcheck
        return selfcheck.main()
    if not a.aether:
        p.error("--aether is required")
    wanted = [r for r in a.rows.split(",") if r]
    for r in wanted:
        if r not in L.TABLE:
            p.error("no row " + r)
    build = os.path.dirname(os.path.dirname(os.path.abspath(a.aether)))

    def find(name):
        for base, _, names in os.walk(os.path.join(build, "tests")):
            if name in names:
                return os.path.join(base, name)
        return os.path.join(build, name)  # missing: the rows that need it report it

    a.lab = a.lab or find("gi_lab")
    a.reference_tool = a.reference_tool or find("reference_render")
    gate = Gate(a)
    gate.machine = machine()
    gate.binaries = {n: digest(b)[:16] for n, b in (("aether", a.aether), ("gi_lab", a.lab), ("reference_render", a.reference_tool))
                     if os.path.isfile(b)}
    gate.prepare()
    gate.collect(wanted)
    if not a.report_only:
        with open(os.path.join(gate.out, "run.log"), "w") as f:
            f.write("\n".join(log_lines) + "\n")
        errors = os.path.join(gate.out, "work", "errors.json")
        with open(errors, "w") as f:
            json.dump(gate.errors, f)
        again = [os.path.join(ROOT, "tools", "heavy.sh"), sys.executable, os.path.abspath(__file__)] + sys.argv[1:] + ["--report-only"]
        return subprocess.run(again, timeout=4 * 3600).returncode
    errors = os.path.join(gate.out, "work", "errors.json")
    if os.path.exists(errors):
        with open(errors) as f:
            gate.errors = json.load(f) + gate.errors
    table = R.evaluate(gate.data, wanted)
    try:
        written = pictures.all_views(gate.data, gate.out)
    except Exception as error:
        written = []
        gate.errors.append({"step": "pictures", "error": str(error)})
    write_report(gate, table, wanted, written, a.commit or commit_of(a.aether),
                 "python3 benchmarks/gate/run.py " + " ".join(sys.argv[1:]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
