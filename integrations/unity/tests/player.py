"""Exercise the Metal plug-in in the built Unity Player, entirely offscreen.

Run under tools/heavy.sh. The project is the one made by make_project.sh.
Only the requested player is started. An existing output directory is never reused.
"""

import argparse
import csv
from hashlib import sha256
import json
from pathlib import Path
import re
import resource
from statistics import median
import struct
import subprocess

HERE = Path(__file__).resolve().parents[1]
PLAN = HERE / "plans/stylized.txt"


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def run(build, project, out):
    app = project / "Player/aethertest.app/Contents"
    player = app / "MacOS/aethertest"
    require(player.is_file(), f"missing Unity player {player}")
    require(not out.exists(), f"use a fresh output directory, not {out}")
    packages = json.loads((project / "Packages/packages-lock.json").read_text())["dependencies"]
    require("com.unity.modules.audio" not in packages, "use the silent room fixture")
    loaded = list(app.rglob("aether_unity.dylib"))
    require(len(loaded) == 1, "expected one native plug-in in the player")
    plugin = digest(loaded[0])
    # Unity signs embedded libraries while building a .app. Compare the supplied asset, too.
    source = digest(build / "unity/aether_unity.dylib")
    require(source == digest(project / "Assets/Plugins/macOS/aether_unity.dylib"), "rebuild with this plug-in")
    shaders = sorted((build / "shaders").glob("*.shader"))
    require(shaders and (build / "shaders/handover.shader").is_file(), "missing Metal shaders")
    out.mkdir(parents=True)
    evidence = {
        "player": digest(player), "plugin_in_player": plugin, "plugin_asset": source,
        "scripts": {s.name: digest(s) for s in sorted((project / "Assets/Scripts").glob("*.cs"))},
        "shaders": {s.name: digest(s) for s in shaders}, "plan": digest(PLAN),
        "room": digest(HERE / "room.txt"), "urp": packages["com.unity.render-pipelines.universal"]["version"],
        "audio_module": False,
    }
    log = out / "player.log"
    # No window, audio module or input. Only the editor build uses -nographics.
    # Use Unity's second display index as an additional safeguard.
    command = [
        str(player), "-batchmode", "-force-metal", "-aether-offscreen", "-monitor", "2",
        "-screen-fullscreen", "0", "-screen-width", "1920", "-screen-height", "1080",
        "-logFile", str(log), "-room", str(HERE / "room.txt"), "-plan", str(PLAN),
        "-out", str(out), "-shaders", str(build / "shaders"),
    ]
    with (out / "stdout.log").open("wb") as output:
        result = subprocess.run(command, cwd=out, stdin=subprocess.DEVNULL, stdout=output,
                                stderr=subprocess.STDOUT, timeout=270)
    require(result.returncode == 0, f"Unity exited {result.returncode}, see {out}")
    # On macOS ru_maxrss is bytes. The player is this process's only child.
    evidence["player_peak_rss_mib"] = round(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss / 1048576, 1)
    return evidence


def verify(out, evidence):
    log = (out / "player.log").read_text(errors="replace")
    match = re.search(r"^RUN offscreen 1920x1080, batch True, Metal, Unity ([\w.]+)", log, re.M)
    require(match, "missing offscreen Unity Metal render")
    device = re.search(r"^RUN host device (.*?), same object as ours: yes, same registry id: yes", log, re.M)
    require(device, "the two queues must use the same Metal device")
    require(log.count("RUN style defaults and range checks passed") == 2 and
            "RUN renderer restarted" in log and "RUN done" in log, "unfinished run")
    diagnostics = log + "\n" + (out / "stdout.log").read_text(errors="replace")
    errors = re.findall(r"^(?:\[aether\]|[a-zA-Z.]*Exception:|Shader error|RUN start:|GfxDevice:.*[Ee]rror).*", diagnostics, re.M)
    require(not errors, errors[:4])
    evidence.update(unity=match[1], device=device[1], target="Unity batch player · URP RenderTexture",
                    output=[1920, 1080], vsync=False, split=True, phases={})
    phases = evidence["phases"]
    for line in PLAN.read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        name, *tokens = line.split()
        settings = dict(item.split("=") for item in tokens)
        stamp = re.search(r"^RUN " + re.escape(name + ": " + line) +
                          r" \| (\d+) frames in ([\d.]+) s, ([\d.]+) ms \| problem ''", log, re.M)
        require(stamp, f"failed or missing Unity phase {name}")
        scale = float(settings.get("scale", 1))
        stats = phases[name] = dict(plan=settings, internal=[round(n * scale) for n in evidence["output"]],
                                     frames=int(stamp[1]), elapsed_s=float(stamp[2]), mean_ms=float(stamp[3]))
        resolved = re.search(rf"^STYLE {name} enabled=(\d+) detail=([\d.]+)", log, re.M)
        styled = int(settings.get("stylized", 0))
        detail = float(settings.get("detail", 0.46 if styled and scale >= 0.999 else 0))
        require(resolved and int(resolved[1]) == styled and abs(float(resolved[2]) - detail) < 1e-5,
                f"unexpected reflection detail for {name}")
        stats["reflection_detail"] = detail if styled and settings["radiance"] == "1" else None
        window = re.search(rf"^WINDOW {name} (\d+) (\d+)", log, re.M)
        require(window, f"missing measurement interval for {name}")
        stats["unix_ms"] = [int(window[1]), int(window[2])]
        require(stats["frames"] > 10 and stats["mean_ms"] > 0, f"no timed frames for {name}")
        stats["fps"] = round(1000 / stats["mean_ms"], 3)
        with (out / f"{name}.csv").open(newline="") as file:
            rows = list(csv.DictReader(file))
        # A batch player can tick scripts without ever scheduling a render. Count actual native events.
        tolerance = max(3, stats["frames"] // 20)
        stats["rendered_frames"] = sum(float(r["begun"]) > 0 for r in rows)
        require(abs(stats["rendered_frames"] - stats["frames"]) <= tolerance, f"missing camera passes for {name}")
        if settings["mode"] == "aether":
            times = [float(r["ours_ms"]) for r in rows if float(r["ours_ms"]) > 0]
            require(abs(len(times) - stats["frames"]) <= tolerance, f"missing GPU submissions for {name}")
            stats["aether_gpu_median_ms"] = round(median(times), 3)
        if "verify" in settings:
            checked = [r for r in rows if int(r["verified"])]
            wrong = sum(any(r[f"f{i}"] != r["expected"] for i in range(5)) for r in checked)
            require(abs(len(checked) - stats["frames"]) <= tolerance and wrong == 0,
                    f"handover {wrong} errors in {len(checked)}")
            stats.update(checked=len(checked), wrong=wrong)
        if "shot" in settings:
            shot = out / f"{name}.png"
            with shot.open("rb") as image:
                header = image.read(24)
            require(header.startswith(b"\x89PNG\r\n\x1a\n") and struct.unpack(">II", header[16:24]) == (1920, 1080), name)
            readback = re.search(rf"^SNAP {name} low=(\d+) high=(\d+) mean=([\d.]+) difference=([\d.]+)", log, re.M)
            require(readback, f"missing camera readback for {name}")
            landmarks = re.search(rf"^ROOM {name} red=True green=True sky=True mirror=(True|False)", log, re.M)
            require(landmarks, f"missing or flipped room landmarks for {name}")
            stats["reflected_window"] = landmarks[1] == "True"
            if settings["mode"] == "aether":
                expected = settings["radiance"] == "1" and (not styled or detail > 0)
                require(stats["reflected_window"] == expected, f"unexpected reflection on metal sphere for {name}")
            low, high, mean, delta = map(float, readback.groups())
            require(high - low >= 30 and 5 < mean < 250, f"blank or clipped render for {name}")
            stats.update(png=digest(shot), mean_luma=mean, mean_rgb_change_from_realistic=delta)
    changed = phases["stylized"]["mean_rgb_change_from_realistic"]
    restored = phases["returned"]["mean_rgb_change_from_realistic"]
    restarted = phases["restarted"]["mean_rgb_change_from_realistic"]
    require(changed > 1 and max(restored, restarted) < min(2, changed / 3),
            f"style change {changed}, restoration {restored}, restart {restarted}")
    print(f"Unity {match[1]} on {device[1]}, peak RSS {evidence['player_peak_rss_mib']} MiB")
    print(f"Mean RGB change {changed}, after restoring {restored}, after restart {restarted}")
    for mode in ("original", "paint", "local"):
        fps = [phases[f"{mode}{i}"]["fps"] for i in (1, 2, 3)]
        print(f"{mode}: {median(fps):.2f} FPS median of three moving trials at native 1920x1080")
    print(f"Five checked pixels per frame, {phases['checked']['checked']} frames with no handover errors")
    (out / "report.json").write_text(json.dumps(evidence, indent=2, ensure_ascii=False) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("project", type=Path)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    folder = args.out.resolve()
    verify(folder, run(args.build.resolve(), args.project.resolve(), folder))
