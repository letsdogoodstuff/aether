# Rendering validation

Status: Stage 0 proposal. Numeric limits are fixed after the reference noise floor is measured and before Aether's
Radiance results are seen, so they cannot be tuned to pass.

## Three images per test

1. **Truth:** Aether's reference path tracer, itself checked against analytic cases (white furnace, direct light form
   factors) and one independent renderer (Blender Cycles).
2. **Lumen:** Unreal 5.8.4 on this Mac. Hardware or software tracing is recorded; the two are never mixed.
3. **Aether:** `radiance` and `fast`, reported separately.

All are compared as linear HDR before tone mapping, with auto exposure, bloom, vignette, grain and motion blur off.

## Pass rule

A controlled scene passes when Aether's error against truth is no worse than Lumen's in every region of interest, not
only on average. The direct Aether-to-Lumen difference is reported beside it, since matching truth and matching Lumen's
look can differ.

Metrics: relative MSE and signed luminance bias in HDR; FLIP on a fixed tone map; per-region mean color ratio for color
bleeding. Before judging lighting, geometry and material agreement is checked using depth, normal and albedo buffers.

## Motion

| Test | Measures |
|---|---|
| Static camera, 120 frames | temporal variance per pixel (flicker) |
| Camera pan, then stop | frames until within tolerance of the converged image |
| Light switched on or off | frames to 50% and 90% of the final value |
| Object crosses the view | residual behind it (ghosting) |
| Sealed box beside a bright exterior | light inside, which should be zero (leaks) |

## Scenes

Controlled, used for pass or fail: Cornell box; window-lit interior; emissive-only room; mirror and glossy room with a
moving object; off-screen emitter; furniture moving indoors. Demonstration, judged by perceptual review: village,
forest, diorama, day and night cycle.

One generator script writes each scene as glTF plus a small lighting file. Aether, Cycles and Unreal import the same files.

## Performance reports

Each states machine, OS, power and thermal state, mode, internal and output resolution, warm-up, frame count, median,
p95 and p99, GPU time per pass and memory. Quality and speed always come from the same settings.

Budgets and gates are judged by the wall clock, not by GPU timers: run the scene for N and for N + 1500 frames with three
frames in flight, and divide the difference by 1500. Timers per pass show where the time goes, but miss some of it:
2026-12-22, realtime GI in stage3 at 720p, timers 4.1 ms, wall clock up to 4.6 ms.

## Unreal sessions

Only with the user's agreement and other apps closed. Everything needed is prepared as one batch, captured to disk,
and Unreal is quit. Stored references record engine version, settings and scene hash.
