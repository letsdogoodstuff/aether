# Stage 3 gate

One command measures the gate of `docs/architecture/radiance.md` and writes the report.

    python3 benchmarks/gate/run.py --aether build/release/bin/aether [--rows gi_time,leak] [--commit HASH]
    python3 benchmarks/gate/run.py --self-check        # no GPU: wrong input must not pass

The build folder must also hold `gi_lab` and `reference_render` (or name them with `--lab`, `--reference-tool`).
numpy and OpenImageIO come from Blender's Python, which `run.py` starts by itself (`AETHER_GATE_PYTHON` overrides).

Output in `benchmarks/out/gate/`: `report.md`, `report.json`, one picture per view (engine, path tracer, difference),
`run.log`. Path tracer images are kept in `references/`, named by a hash of scene, geometry, view, size and tracer
sources; each is rendered once, one `tools/heavy.sh` hold per slice, until the standard error of its mean is at most
0.5 % of the indirect light over the image and 2 % in every region.

| Row | Measured in | How |
|---|---|---|
| GI time | engine | GPU timers of the `gi.*` passes, 36 half-second windows, 1 frame in 8 timed alone; a run whose windows differ by more than 5 % is repeated, and every run is listed. Checked against the wall clock (long against short capture): time no timer explains counts against the limit |
| Ray rate | lab | screen probe rays over the time of `gi.trace`; the engine reports no ray count |
| Indirect | engine | `indirect` buffer against path tracer total - emission - direct light of sun and lamp |
| Regions | engine | FLIP and relMSE shown; needs Lumen images to be judged |
| Leak | engine | brightest 16x16 block of the sealed room over sunlit level ground; passes only if the control (door away) fails |
| Switch | lab | `gi_lab --react`, lamp off; engine captures start from darkness |
| Flicker | lab | `gi_lab --sequence`; needs a Lumen sequence to be judged |

`limits.py` holds the table of radiance.md word for word; the self-check compares them.

Engine, lab and path tracer are given the same reduced scene (`gate_scene.py`): a uniform sky instead of the gradient
environment map, and matte surfaces that reflect 4 % as every dielectric of the engine does. The report states both.

Captures that are measured or compared use a fixed EV100 with bloom and local exposure off, and rows read the HDR
buffers. `*_default_look.png` are the engine's defaults, for showing to people.

The repetition after fixes is the same command with the new binary and a new `--out`; give `--cache` the old
`references/` folder to keep the path tracer images. `--resume` keeps engine sessions already done after an interrupted run.

Every timing carries the verdict of `tools/memwatch.cpp` (`--memwatch`, default: the program `tools/heavy.sh` builds).
A timing run also does not count in a time of known other load (`--disturbed HH:MM:SS-HH:MM:SS,...`).
`--reference-note` puts into the report's header when and from what commit the path tracer images come.
