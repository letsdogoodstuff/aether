# Side by side with Unreal 5.8 (Lumen)

Unreal and Aether draw the same scenes from the same JSON files; the path tracer says who is nearer. Clean room: these
scripts use the installed editor through its Python API and public documentation only.

## Before

- Only the lead starts Unreal, without asking (CLAUDE.md rule 2). Unreal runs alone on this 16 GB machine: all other
  agents must be paused first.
- At least 15 GB of disk free; everything Unreal writes stays under `--work` (project, shader and derived data caches).
- `--village`, needed: the village's export (village_*.json, their .glb, the engine's project); it is not in the
  repository. `--truth-dir`, needed: path tracer images as `benchmarks/gate/run.py` keeps them (`<its --work>/references`).
- `--work` is where everything goes: by default `$AETHER_BENCH_WORK`, else `build/unreal` in the repository.

## Run

    python3 benchmarks/unreal/run.py --village DIR --truth-dir DIR

Phases, also one by one: `prepare` (no Unreal), `check`, `render`, `perf`, `evaluate`. The same command again goes on
where it stopped: finished steps are in `<work>/state.json`. To stop: `touch <work>/STOP` (remove it before the next
start). It stops by itself below 15 GB free disk or at critical memory pressure.

`check` comes first and `render` does not start unless it passes: calibration planes under each light type against
closed forms (within 5 %), then depth, normal and base colour of village_day and stage3 against ours. `--accept-check`
renders anyway; the report then says the check did not pass.

Aether's pictures, motion tests and frame times of the same views (GPU, under `tools/heavy.sh`, not beside Unreal):

    python3 benchmarks/unreal/aether.py --aether <build>/bin/aether --village DIR
    python3 benchmarks/unreal/run.py evaluate --truth-dir DIR

## Where to look

| what | where |
|---|---|
| what the batch does, live | `tail -f <work>/run.log <work>/batch.log`; the editor's own output: `<work>/logs/check_1.log`, `render_1.log` |
| steps done and failed, facts read back from the editor | `<work>/state.json` |
| scene check | `<work>/report/check.md` |
| report, sheets, video | `<work>/report/` |

## How the scene maps

See "How the light was mapped" in the report (`evaluate.py`, `MAPPING_TEXT`) with the documentation pages. Two kinds of
picture:

- **for the numbers** ("flat"): a level with only what the file says; manual exposure; bloom, vignette, grain, motion
  blur, fringe, local exposure off; no tone curve; linear EXR; screen percentage 100. Under a computed sky the air is on in
  both, with the haze near the ground that each engine gives a new scene, and clouds are in neither. Such views are not
  compared with the path tracer, which knows no air. That is the only reason: no view, the village at night included, was
  left out for its result. Our capture without air (`RenderRequest::without_air`, as `reference_view` uses it) can bring the
  rows back for surfaces nearby, if Unreal's pictures are made without fog too.
- **for the eye** ("default"): the editor's Basic level with its values (`<village>/default_look.json`), PNG. "Same sun"
  (`same_light`) shows the light of the same sun and sky on the same things: no fog and no clouds in either engine, also in the flight
  through the village. "Untouched" and "new project" show each engine as it comes, with fog and clouds in both. The frame times
  are taken with fog and clouds on our side, and without them on Unreal's.

## Limits of what it shows

- Lumen hardware ray tracing on macOS is documented as experimental. Identical hw and sw pictures mean it was not
  active; the report says so.
- Unreal's pictures are rendered by Movie Render Queue (offline); speed is measured separately in `-game`.
- Aether's flicker number is from its live picture, which averages for as long as the camera stands.
- "Frames to 90 %" takes the mean of the last 8 of 60 recorded frames as the goal; a slower remainder is not seen.
- `dryrun/` style tests with a stand-in `unreal` module prove the scripts' own logic, not that the editor takes the calls.

## The scripts as they ran

`run.py`, `ue_batch.py`, `common.py` and `rect_test.py` are those of the sessions of 2026-12-23, changed since only in
which folders they take by default, which arguments they ask for, and on 2026-12-24 in the haze and clouds of the pictures for the
numbers. That last change to `ue_batch.py` has not run in the editor yet, only with a stand-in `unreal` module; the sessions before
it had no height fog in Unreal's pictures for the numbers, and no air in ours. It deletes all of the Basic level but its fog; if the
editor keeps an actor, the script stops and names it.
`aether.py` and `switch_end.py` need `benchmarks/gate/live.py` and `live.cpp`, the gate's program on the live picture.

| script | what |
|---|---|
| `halves.py`, `test_halves.py` | relMSE with the path tracer's noise taken out, from two halves of the reference |
| `noise.py`, `runs.py` | the same by region, with its uncertainty; over several runs of ours |
| `direct.py` | direct light alone on one region, against the closed form |
| `switch_end.py` | a lamp switched off, against runs that had it off all along (run with one start only, in a rehearsal) |

## The reference of a view

In scenes without a computed sky Aether, Lumen HW and Lumen SW are compared against one picture: the engine's own path tracer
on the ray scene that the renderer keeps. The tracer of a JSON scene would ignore textures.

    tools/heavy.sh cmake --build --preset release --target reference_view -j 6
    tools/heavy.sh build/release/benchmarks/unreal/reference_view job.json     # exit 3: run the same line again

`job.json`: the project, the commands that make the scene, and the view. `look_at` and `fov_y` (vertical, degrees) are
those of the camera; `ev100` is that of the pictures compared.

    {"project": "/path/to/project",
     "setup": [{"cmd": "scene.load", "args": {"path": "village_night.scene", "discard": true}}],
     "camera": {"position": [x, y, z], "look_at": [x, y, z], "fov_y": 40},
     "ev100": 2.193268, "width": 1280, "height": 720, "samples": 4096, "out": "/path/to/night.exr"}

It writes `night.exr.ours.exr`, the radiance capture of 64 pictures (`frames`), and `night.exr`, the reference in linear
light; both in nits. With `samples` 0 or left out, only our picture is drawn.

**Compare `night.exr` with `night.exr.ours.exr`, not with a capture of the game.** Both have the light of the game, with the sky's
clouds and its haze below the horizon, but no air, fog or mist in front of anything, as the path tracer knows none. Ours is also
without lens effects and tone curve, and has particles, which the path tracer does not see. Until version I this program took the
haze out of the sky as well. Below the horizon the path tracer then saw sunlit ground, 1.9 to 9 times as bright as the haze, so that walls in
the open had 18 to 24 % less bounced light in the game's capture than in `night.exr` (Mossbell by day, 2026-12-24): an error of the comparison.

## Is the reference the same as the stored one

    $BPY benchmarks/unreal/check_reference.py new.exr stored.exr          # $BPY: see benchmarks/README.md

Passes if the means agree within 0.5 % and the relMSE between the two is no larger than their noise stands for. Measured
2026-12-23, night village, 1280x720, 4096 samples, this tool at 5ce648ee against the image first made at d2ae486: mean
ratio 1.00000, relMSE 0.000000 (noise of the two 0.002375).
