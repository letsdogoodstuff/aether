#!/usr/bin/env python3
"""Why Unreal's plane under a rect light reads 1.99 times the closed form (lumens / pi, the documented conversion). Two
more planes: the same light given in candela, and a light of the same area but another shape. For the end of a later
Unreal session, alone on the machine:

    python3 rect_test.py [--work DIR]

Needs add_lights() in ue_batch.py to honour a light's "candela" (see CHANGE below); it refuses to start without it.
Read: candela plane at 1.0 and lumens plane at 2.0 -> Unreal turns a rect's lumens into twice the documented candela.
Both at 2.0 -> the rect's emission itself. Another ratio for the other shape -> it depends on the shape."""
import argparse
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, HERE)
import common as C  # noqa: E402
import run as R  # noqa: E402

CHANGE = '''in add_lights(), after the rect's intensity is set:
                if "candela" in light:
                    comp.set_editor_property("intensity_units", unreal.LightUnits.CANDELAS)
                    comp.set_editor_property("intensity", float(light["candela"] * top))'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--work", default=C.WORK)
    p.add_argument("--unreal", default=R.UNREAL)
    a = p.parse_args()
    a.work = os.path.abspath(a.work)
    a.restarts, a.session_minutes, a.min_free_gb, a.max_swap_gb = 1, 30, C.MIN_FREE_GB, 8.0
    with open(os.path.join(HERE, "ue_batch.py")) as f:
        if '"candela"' not in f.read():
            raise SystemExit("ue_batch.py does not honour candela yet. Add " + CHANGE)
    job = C.read_json(os.path.join(a.work, "job_render.json"))
    base = next(l for l in job["levels"] if l["name"] == "calib_rect")
    plain = C.read_json(base["doc"])
    lamp = plain["lights"][0]
    lumens = lamp["lumens"]

    def expected(width, height):
        radiance = lumens / (math.pi * width * height)
        return C.ALBEDO * radiance * C.rect_irradiance_factor(width, height, 1.0)

    levels, order = [], []
    for name, change, size in (("calib_rect_cd", {"candela": lumens / math.pi}, (0.5, 0.5)),
                               ("calib_rect_long", {}, (1.0, 0.25))):
        doc = dict(plain, lights=[dict(lamp, width=size[0], height=size[1], **change)], expected_nits=expected(*size))
        path = os.path.join(a.work, "scenes", "calib", name + ".json")
        C.write_json(path, doc)
        level = dict(base, name=name, scene=name, doc=path)
        levels.append(level)
        out = os.path.join(a.work, "renders", name)
        like = next(s for s in C.read_json(os.path.join(a.work, "job_check.json"))["order"]
                    if s["kind"] == "render" and s["level"] == "calib_rect")
        order += [{"kind": "level", "key": "level:" + name, "level": name},
                  dict(like, key="render:" + name, id=name, level=name, out=out)]
    C.write_json(os.path.join(a.work, "job_rect.json"), dict(job, levels=levels, order=order))
    R.editor_session(a, os.path.join(a.work, "AetherCompare"), "rect")
    gain = C.read_json(os.path.join(a.work, "report", "check.json"))["calibration"]["gain"]
    python = "/Applications/Blender.app/Contents/Resources/5.2/python/bin/python3.13"
    read = ("import sys,glob,numpy as n,OpenImageIO as o\n"
            "i=o.ImageInput.open(sorted(glob.glob(sys.argv[1]+'/*.exr'))[0]).read_image('float')\n"
            "h,w=i.shape[:2]; c=i[h//2-8:h//2+8,w//2-8:w//2+8,:3]\n"
            "print(float((c*n.array([0.2126,0.7152,0.0722])).sum(-1).mean()))")
    import subprocess
    for level in levels:
        value = subprocess.run([python, "-I", "-c", read, os.path.join(a.work, "renders", level["name"])],
                               capture_output=True, text=True, timeout=120, check=True).stdout
        want = C.read_json(level["doc"])["expected_nits"]
        print(f"{level['name']}: {float(value) / gain:.2f} nits, closed form {want:.2f}, ratio {float(value) / gain / want:.3f}")


if __name__ == "__main__":
    main()
