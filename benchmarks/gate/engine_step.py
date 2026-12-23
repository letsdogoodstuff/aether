"""One short session with the engine: load a gate scene by command, capture, leave. Run under tools/heavy.sh.

    python3 engine_step.py job.json
"""
import json
import os
import queue
import shutil
import signal
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(ROOT, "tests", "render"))
sys.path.insert(1, HERE)
import benchmarks as engine_benchmarks  # noqa: E402  (tests/render/benchmarks.py: the MCP client)
import gate_scene  # noqa: E402


class Client(engine_benchmarks.Client):
    """The benchmarks' client, with a time limit on every answer."""
    answer_within = 120.0

    def rpc(self, method, params):
        if not hasattr(self, "lines"):
            self.lines = queue.Queue()
            threading.Thread(target=lambda: [self.lines.put(l) for l in self.p.stdout], daemon=True).start()
        self.n += 1
        self.send({"jsonrpc": "2.0", "id": self.n, "method": method, "params": params})
        try:
            r = json.loads(self.lines.get(timeout=self.answer_within))
        except queue.Empty:
            raise SystemExit(f"no answer from the engine to {method} within {self.answer_within:.0f} s")
        assert r["id"] == self.n, r
        return r


def load(client, job):
    """scene.new, assets.import + assets.instantiate, lights and sky by command."""
    models = os.path.join(job["project"], "models")
    os.makedirs(models, exist_ok=True)
    name = os.path.basename(job["glb"])
    target = os.path.join(models, name)
    if not os.path.exists(target) or open(target, "rb").read() != open(job["glb"], "rb").read():
        shutil.copyfile(job["glb"], target)
    client.command("scene.new", discard=True)
    ref = "models/" + name
    started = time.time()
    # The files store nits, so one unit of glTF emissive is one nit.
    client.command("assets.import", path=ref, emissive_nits_per_unit=1)
    while True:
        info = client.command("assets.inspect", asset=ref)[0]
        if info["status"] in ("ready", "failed") and not info.get("importing"):
            break
        if time.time() - started > job.get("import_limit", 600):
            raise SystemExit("the import did not finish in time: " + json.dumps(info)[:500])
        time.sleep(0.5)
    if info["status"] != "ready":
        raise SystemExit("the import failed: " + json.dumps(info)[:2000])
    imported = {k: info.get(k) for k in ("status", "triangles", "memory_bytes", "warnings")}
    imported["seconds"] = round(time.time() - started, 1)
    imported["root"] = client.command("assets.instantiate", asset=ref)[0]["path"]
    doc = json.load(open(job["scene"]))
    client.call("aether_apply", label="lights and sky", ops=gate_scene.light_operations(doc))
    return imported


def main():
    job = json.load(open(sys.argv[1]))
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(124))  # so that the engine is ended too
    client = Client(job["aether"], job["project"])
    result = {"captures": []}
    try:
        result["import"] = load(client, job)
        doc = json.load(open(job["scene"]))
        # What is measured or compared has no lens or grading: manual exposure (the capture's EV100), bloom and local
        # exposure off. Sent only if this engine knows them. "look" captures are the engine's defaults, for people.
        known = client.command("render.settings")[0]
        plain = {k: 0 for k in ("bloom", "local_exposure", "exposure_compensation", "aerial_perspective") if k in known}
        for c in job.get("captures", []):
            for name, position in c.get("move", {}).items():
                client.call("aether_apply", label="move " + name, ops=[
                    {"op": "patch", "entity": result["import"]["root"] + "/" + name, "patch": {"Transform": {"position": position}}}])
            cam = next(x for x in doc["cameras"] if x["name"] == c["camera"])
            look = c.get("look", False)
            record, warnings = client.command(
                "capture", view={"position": cam["position"], "look_at": cam["target"], "fov_y": {"deg": cam["vfov_deg"]}},
                width=c["width"], height=c["height"], frames=c["frames"], exposure="auto" if look else cam["ev100"],
                buffers=c["buffers"], settings=dict({"mode": "radiance"}, **({} if look else plain)), name=c["name"],
                exr=c.get("exr", True))
            record["warnings"] = warnings
            result["captures"].append(record)
    finally:
        client.stop()
    with open(job["result"], "w") as f:
        json.dump(result, f, indent=1)


if __name__ == "__main__":
    main()
