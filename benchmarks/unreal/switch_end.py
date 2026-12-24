"""Lamp off against the true end: five starts (processes), each a switch run and a separate run that had the lamp off all
along for 640 pictures; all cut off at the recording's white. Run so far with one start only, in a rehearsal.
python3 switch_end.py run  WORK_AETHER GATE_LIVE OUT     (under tools/heavy.sh; goes on where it stopped)
python3 switch_end.py read OUT GATE_DIR
WORK_AETHER: an aether.py work folder of that build (motion.job.json and the project it names)."""
import json
import os
import subprocess
import sys

STARTS, SETTLE, AFTER, OFF, END = 1 if os.environ.get("AETHER_REHEARSAL") else 5, 256, 180, 640, 32


def run(work, program, out):
    os.makedirs(out, exist_ok=True)
    template = json.load(open(os.path.join(work, "motion.job.json")))
    switch = next(r for r in template["runs"] if r["name"] == "switch")
    lamp_off, lamp_on = switch["events"][0]["ops"], switch["after"]
    after = dict(switch, pictures=SETTLE + AFTER, blocks=[SETTLE - 1, SETTLE + AFTER], events=[{"at": SETTLE, "ops": lamp_off}])
    end = dict(switch, name="off", before=lamp_off, pictures=OFF, blocks=[OFF - END, OFF], events=[], after=lamp_on)
    for n in range(STARTS):
        stem = os.path.join(out, f"start{n}")
        if os.path.exists(stem + ".done"):
            continue
        job = dict(template, runs=[after, end], out=stem, limit=150)
        json.dump(job, open(stem + ".job.json", "w"), indent=1)
        subprocess.run([program, stem + ".job.json"], check=True, timeout=160)
        open(stem + ".done", "w").close()


def read(out, gate_dir):
    import numpy as np
    sys.path.insert(0, gate_dir)
    import live
    white = live.nits(live.SWITCH_EV100)

    def blocks(name):
        means = live.read(os.path.join(out, name))["block_means"]
        return np.stack([means[i] for i in sorted(means)]) * white

    switch = [blocks(f"start{n}.switch") for n in range(STARTS)]  # index 0: the last picture before
    ends = [blocks(f"start{n}.off").mean(0) for n in range(STARTS)]
    end = np.mean(ends, axis=0)
    common = np.all([np.abs(a[0] - end) > 0.2 for a in switch], axis=0)
    result = {"blocks_share": float(common.mean()), "recorded": AFTER,
              "end_runs_differ_by": float(max(np.abs(e - end)[common].sum() for e in ends) / np.abs(switch[0][0] - end)[common].sum())}
    for label, left_of in (("absolute", lambda a: np.abs(a - end)[common].sum() / np.abs(a_start - end)[common].sum()),
                           ("mean_light", lambda a: (a - end)[common].sum() / (a_start - end)[common].sum())):
        frames, at = [], {20: [], 118: [], AFTER: []}
        for seq in switch:
            a_start = seq[0]
            left = [float(left_of(f)) for f in seq[1:]]
            above = [t for t, v in enumerate(left, 1) if abs(v) > 0.1]
            last = above[-1] if above else 0
            frames.append(last + 1 if last < len(left) else None)
            for t in at:
                at[t].append(left[t - 1])
        counted = [AFTER + 1 if f is None else f for f in frames]  # None sorts behind every number
        median, worst = int(np.median(counted)), max(counted)
        result[label] = {"frames_each": frames, "frames_median": None if median > AFTER else median, "frames_worst": None if worst > AFTER else worst,
                         "left_after": {t: {"median": float(np.median(v)), "worst": float(max(v, key=abs))} for t, v in at.items()}}
    print(json.dumps(result, indent=1))


if __name__ == "__main__":
    if sys.argv[1] == "run":
        run(*sys.argv[2:5])
    else:
        read(*sys.argv[2:4])
