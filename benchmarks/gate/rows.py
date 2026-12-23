"""The gate's rows from collected files. run.py collects them on the GPU; selfcheck.py makes them up.

`data` holds what was collected:
  cameras   {view: camera of the scene JSON}            views are "stage3/main", "stage3_sealed/main", ...
  regions   {view: [region]}
  timing    {view: [{"short": capture record, "long": [records], "windows": [records]}, one per run]}
  images    {view: capture record with images[{buffer, exr}]}
  truth     {view: path of the path tracer's EXR}
  controls  {name: capture record} of the sealed room with an opening
  lab       {"bench": text, "switch": text, "flicker_result": numbers}
  outdoor   nits of level ground outside
Anything may be missing; its rows then read "not measured".
"""
import limits as L
import measure as T


def buffers(data, view):
    record = data.get("images", {}).get(view)
    if not record:
        return None
    return T.engine_buffers({i["buffer"]: i["exr"] for i in record["images"] if "exr" in i})


def row(key, value, verdict, where, note, **detail):
    name, passes, rethink = L.TABLE[key]
    return {"key": key, "criterion": name, "pass": passes, "rethink": rethink, "result": value, "verdict": verdict,
            "measured_in": where, "note": note, "detail": detail}


def unmeasured(key, why, where="-", **detail):
    return row(key, "-", L.UNMEASURED, where, why, **detail)


def worst(verdicts):
    """The verdict of several views of one row."""
    for v in (L.RETHINK, L.BETWEEN, L.UNMEASURED, L.PASS):
        if v in verdicts:
            return v
    return L.UNMEASURED


def gi_time(data):
    views = {v: T.gi_time(c) for v, c in data.get("timing", {}).items()}
    good = {v: r for v, r in views.items() if r["ms"] is not None}
    if not good:
        return unmeasured("gi_time", "no run with 300 timed frames and half-second medians within 5 % of each other", views=views)
    verdicts = []
    for r in good.values():
        verdict = L.judge("gi_time", r["ms"])
        # Budgets are judged by the wall clock: timers can miss work, so they cannot pass a row on their own.
        if verdict == L.PASS:
            verdict = L.UNMEASURED if "bound_ms" not in r else L.PASS if r["bound_ms"] <= 5.5 else L.BETWEEN
        verdicts.append(verdict)
    view = max(good, key=lambda v: good[v].get("bound_ms", good[v]["ms"]))
    r = good[view]
    verdict = worst(verdicts)
    note = (f"worst of {len(views)} view(s): {view}; sum of the gi.* pass medians, engine GPU timers. All passes "
            f"{r['all_passes_ms']:.2f} ms, wall clock of a whole frame "
            + (f"{r['wall_ms']:.2f} ms, so the GI passes take at most {r['bound_ms']:.2f} ms" if "bound_ms" in r else "not measured"))
    if "bounced light" in r["passes_ms"]:
        note += f"; `bounced light` ({r['passes_ms']['bounced light']:.2f} ms), which puts the result on the picture, is not in the sum"
    runs = sum(len(v["runs"]) for v in views.values())
    dropped = sum(v["dropped"] for v in views.values())
    note += (f"; slow phase checked: {len(r['runs'][r['kept']]['windows_ms'])} half-second medians within "
             f"{r['runs'][r['kept']]['window_spread']:.1%}; {dropped} of {runs} runs dropped; memory traffic of the run that counts: "
             f"{r['runs'][r['kept']]['traffic'][0]}")
    if len(good) < len(views):
        verdict = worst([verdict, L.UNMEASURED])
        note += "; views without a run that counts: " + ", ".join(v for v in views if v not in good)
    return row("gi_time", f"{r['ms']:.2f} ms", verdict, "engine", note, views=views)


def ray_rate(data):
    text = data.get("lab", {}).get("bench")
    r = T.lab_ray_rate(text) if text else {"mrays": None}
    if r["mrays"] is None:
        return unmeasured("ray_rate", "the engine gives no ray count; the lab's bench run is missing")
    mark = data["lab"].get("bench_traffic", ["not checked"])[0]
    note = (f"LAB, not engine: {r['rays']} screen probe rays (cache lookup at the hit) over the {r['trace_ms']:.2f} ms of "
            "gi.trace; cache rays are not counted")
    note += f"; memory traffic: {mark}; no half-second medians in the lab"
    return row("ray_rate", f"{r['mrays']:.0f} Mrays/s ({mark})",
               L.UNMEASURED if mark == "disturbed" else L.judge("ray_rate", r["mrays"]), "lab", note, **r)


def compared(data):
    """(view, engine, truth, regions, camera) for every view with both pictures and a room with light in it."""
    for view in sorted(data.get("truth", {})):
        if "sealed" in view:
            continue
        engine = buffers(data, view)
        if engine is not None:
            yield view, engine, T.truth_buffers(data["truth"][view]), data["regions"].get(view, []), data["cameras"][view]


def indirect(data):
    views = {}
    for view, engine, truth, regions, _ in compared(data):
        r = T.indirect(engine, truth, regions)
        r["noise"] = T.noise(truth, regions)
        r["converged"] = T.converged(r["noise"])
        r["agreement"] = T.agreement(engine, truth)
        r["verdict"] = L.judge("indirect", r["bias"] if r["converged"] else None)
        views[view] = r
    measured = {v: r for v, r in views.items() if r["bias"] is not None}
    if not measured:
        return unmeasured("indirect", "needs engine captures and path tracer images")
    view = max(measured, key=lambda v: abs(measured[v]["bias"]))
    value = ", ".join(f"{r['bias']:+.1%} {v.split('/')[1]}" for v, r in measured.items())
    note = f"engine `indirect` buffer against path tracer total - emission - direct of the lights; worst: {view}"
    if not all(r["converged"] for r in views.values()):
        note += "; a reference is not converged, so it cannot pass"
    return row("indirect", value, worst([r["verdict"] for r in views.values()]), "engine", note, views=views)


def regions(data):
    views = {view: T.region_errors(engine, truth, data["regions"].get(view, []))
             for view, engine, truth, _, _ in compared(data)}
    flat = [(r["rel_mse"], v, n) for v, rs in views.items() for n, r in rs.items()]
    if not flat:
        return unmeasured("regions", "needs Lumen images, and engine and path tracer images")
    mean = sum(f for f, _, _ in flat) / len(flat)
    top = max(flat)
    return row("regions", f"relMSE mean {mean:.3f}, worst {top[0]:.3f} ({top[2]})", L.judge("regions", mean), "engine",
               "no Lumen images (user decision 2026-12-22): the engine's error is shown, not judged", views=views)


def leak(data):
    views, controls = {}, {}
    for view in data.get("cameras", {}):
        engine = buffers(data, view) if "sealed" in view else None
        if engine is None:
            continue
        r = T.leak(engine, data["outdoor"])
        truth = data.get("truth", {}).get(view)
        if truth:
            r["path_tracer_max_nits"] = float(T.truth_buffers(truth)["total"].max())
        r["verdict"] = L.judge("leak", r["share"])
        views[view] = r
    for name, record in data.get("controls", {}).items():
        engine = T.engine_buffers({i["buffer"]: i["exr"] for i in record["images"] if "exr" in i})
        controls[name] = T.leak(engine, data["outdoor"])
    if not views:
        return unmeasured("leak", "needs an engine capture of the sealed room")
    measured = {v: r for v, r in views.items() if r["share"] is not None}
    if not measured:
        return unmeasured("leak", "the capture of the sealed room does not show a room", views=views)
    r = max(measured.values(), key=lambda r: r["share"])
    verdict = worst([v["verdict"] for v in views.values()])
    seen = {n: c["share"] for n, c in controls.items() if c["share"] is not None}
    shown = ", ".join(f"{n} {s:.3%}" for n, s in seen.items()) or "none"
    note = (f"controls, same room and meter with an opening to the lit room: {shown}. Outdoor = sunlit level ground, "
            f"{data['outdoor']:.0f} nits; image mean {r['mean_share']:.3%}; HDR, 1 % and over counts as visible")
    # A zero means something only if the same measurement fails a room with an opening.
    if verdict == L.PASS and not (seen.get("door away", 0) >= 0.01):
        verdict = L.UNMEASURED
        note += "; the control with the door away did not fail, so the meter is not shown to see a leak"
    value = f"{r['share']:.3%}" + (f" (control, door away: {seen['door away']:.2%})" if "door away" in seen else "")
    return row("leak", value, verdict, "engine", note, views=views, controls=controls)


def switch(data):
    text = data.get("lab", {}).get("switch")
    r = T.lab_switch(text) if text else {"frames": None}
    if r["frames"] is None:
        return unmeasured("switch", "engine captures start from darkness; the lab run is missing or the switch changes "
                          "too little of the picture", **r)
    value = "never" if r["frames"] < 0 else f"{r['frames']} frames"
    note = (f"LAB, not engine: lamp off; over the {r['changed_share']:.0%} of 16x16 blocks it changes by more than a "
            f"fifth, {r['nits_before']:.3g} to {r['nits_after']:.3g} nits")
    return row("switch", value, L.judge("switch", r["frames"]), "lab", note, **r)


def flicker(data):
    """The lab writes its frame sequence only as tone-mapped PNGs, so there is no HDR number and the row stays empty."""
    r = data.get("lab", {}).get("flicker_result") or T.flicker(data.get("lab", {}).get("flicker", []))
    if r["mean_levels"] is None:
        return unmeasured("flicker", "engine captures start from darkness; the lab's frame sequence is missing", **r)
    note = (f"no HDR frame sequence exists, and no Lumen one. Information only, LAB, GI light, {r['frames']} frames, through "
            f"the lab's exposure and tone curve: std {r['mean_levels']:.3f} mean, {r['p99_levels']:.2f} p99 of 255")
    return unmeasured("flicker", note, "lab", **r)


ROWS = {"gi_time": gi_time, "ray_rate": ray_rate, "indirect": indirect, "regions": regions, "leak": leak,
        "switch": switch, "flicker": flicker}


def evaluate(data, wanted=None):
    return [ROWS[k](data) for k in ROWS if wanted is None or k in wanted]
