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

A GPU time counts only if the CPU moved under 8 GB/s of memory meanwhile, whoever caused it. `tools/heavy.sh` says so after
every run, and `tools/memwatch.cpp` logs it beside a measurement. CPU and GPU share the memory, so the GPU gets slower at
full clock; load on the CPU without much memory traffic changes nothing. Measured 2026-12-23 on the Mac mini M4 (macOS
26.6.1) with the live window at 1920x1080 native, medians of quarter seconds, while two threads copied memory:

| CPU traffic, GB/s | under 8 | 8 to 12 | 12 to 17 | 17 to 25 | 25 to 35 | 35 to 50 | 50 to 62 |
|---|---|---|---|---|---|---|---|
| Fast, GPU time (9.54 ms) | up to +1.3 % | +1.7 % | +2.9 % | +6.9 % | +10.7 % | +20.0 % | +26.4 % |
| Radiance, GPU time (13.07 ms) | up to +0.2 % | +3.1 % | +4.1 % | +7.3 % | +12.6 % | +22.5 % | +29.0 % |

So streaming in a game has to stay under 8 GB/s of memory traffic in total, reading and writing counted, or it costs frames.

## Unreal sessions

Only the lead starts one, alone on the machine and through `tools/heavy.sh`. Everything needed is prepared as one batch,
captured to disk, and Unreal is quit. Stored references record engine version, settings and scene hash.

## Light of the sky on level ground against Lumen and the path tracer

Measured 2026-12-24: an empty level floor (albedo 0.18, roughness 0.8), clear sky without clouds, sun 35 degrees up, Radiance mode, no fog. "Seen"
is the light that five pictures of the sky bring to a level surface; "arrives" is what the floor sends up without the sun's part, times
pi over its albedo. Sky pictures 256x256; floor 160x90 (path tracer), 320x180 (Aether and Unreal). The floor's own gloss is in it, so the exact quotient is not 1 but 1.105.

| | seen, lux | arrives, lux | arrives / seen |
|---|---|---|---|
| path tracer, 4096 samples, before version F | 6093 | 6736 | 1.105 |
| Aether, before version F | 6090 | 6788 | 1.115 |
| path tracer, 1024 samples, version I | as Aether | 5843 | 0.860 |
| Aether, version I | 6795 | 5893 | 0.867 |
| Unreal 5.8, hardware Lumen | 7198 | 5898 | 0.819 |

The rows from before version F (captured 2026-12-24, 01:28 and 02:02) are without the haze near the ground, and with `SkyLight.diffuse`
at 1 where it is 0.75 since. Those of version I (14:11) are as Aether is by default, with the haze, but for the clouds, which are
off in all rows; Unreal's row has no fog. With
`SkyLight.diffuse` at 1 the path tracer has 7501 lux and 1.104 in version I, so the haze changes the sky and not the quotient.

Aether is within 1 % of the path tracer in both. Unreal shows a sky 0.08 stops brighter than ours in version I (0.24 before version F) and lights the
ground with 0.43 stops less than that sky gives, ours with 0.35 stops less; the cause in Unreal is not known. Without gloss the path tracer has 0.977, and 0.999 with the 2.2 % that the gloss takes from the matte part, so the measure holds.

## The Sunken Vault against Lumen and the path tracer

Measured 2026-12-23: Ekadia's vault, seven lamps with traced shadows, 1920x1080 native, still camera, engine commit 62127a5 in
Radiance mode, Unreal 5.8 with hardware Lumen. The flames give no light of their own in any of the three. Indirect light, mean
luminance of a patch; reference: our path tracer, 256 samples, standard error of a patch 0.1 to 0.8 %.

| view, patch | reference, nits | Aether / reference | Lumen / reference |
|---|---|---|---|
| eye, left wall | 0.1635 | 0.98 | 0.86 |
| eye, right side wall | 0.3329 | 0.95 | 0.68 |
| eye, front floor | 0.1561 | 0.97 | 0.93 |
| eye, back wall right of the gate | 0.1499 | 0.99 | 0.89 |
| eye, pillar panel | 0.1512 | 0.97 | 0.89 |
| above, orange floor | 0.0950 | 1.02 | 0.75 |
| above, orange back wall | 0.1654 | 0.99 | 0.89 |
| above, blue floor | 0.0404 | 0.98 | 0.91 |
| above, blue back wall | 0.0613 | 0.96 | 0.90 |
| above, barrel | 0.0591 | 1.20 | 0.98 |

What this does not say: nothing about motion, where ours is still grainy near the torches. The path tracer is our own, checked
against furnace tests and Cycles, not against Unreal's. Lumen's indirect light is its picture without bloom minus its picture
with direct light only. On the barrel one flat board of the lid is too bright in ours (open). Direct light agrees between the
engines within 9 % per patch, everything together within 6 %. Both lack the mirrored flames that the path tracer shows on
rough walls, up to 1.73 of 7.11 nits.

Time per picture: Lumen 48.8 ms from above and 45.1 ms at eye level at 100 % resolution (30.8 and 28.8 ms with its default
upscaling), Aether 21.8 and 19.8 ms.

### What the torches' own holders shade

There is no rule in ours that spares what stands around a lamp: iron ring and arm of a torch throw shadows like everything else. The one exception is a surface
that glows with `emissive_lights` off and casts no shadow, the flame itself: the light of lamps passes it, in the picture and in the path tracer. Measured 2026-12-24, the eye view, 1920x1080
native, Radiance mode, engine a4ebd56d with version ten's clouds and vignette, nits without lens effects; in the middle column the holders' `cast_shadows` is off:

| place | Aether | without the holders' shadow | Unreal 5.8 |
|---|---|---|---|
| floor beside the pedestal | 0.299 | 0.732 | 0.240 |
| floor in front of the figure | 0.544 | 1.065 | 0.497 |
| floor, lower right: a bright patch in Unreal | 0.511 | 0.892 | 0.680 |
| wall below the lamp | 0.985 | 1.295 | 1.258 |

So the shadow is there, and on the floor about as deep as Unreal's. Its edge differs, and that is the size of the lamp. All lamps but the one in view off, direct light only: with our lamp of 4 cm radius,
which is close to the iron, the shadow of ring and arm runs out into a gradient; with `source_radius` 0 the same engine draws the dark floor, the bright patch and
the slits of light on the wall that Unreal's picture has. Unreal was given the same 4 cm (read back in the editor). Our path tracer, with 4 cm too, agrees with ours on the patch
within 0.05 stops, where Unreal is 0.36 stops brighter: for a lamp of that size the soft picture is the right one.

What the game itself does (Unity: `TorchShadows.cs`, `LightMarkerNode.cs`, `InstancedGroup.cs`, `PC_RPAsset.asset`): placed models cast shadows, torches too; a lamp is a point
without size; the four nearest lamps get a shadow, at 85 % of its depth and with a narrow filter at the edge, the others none [read, not rendered]. So the game's look is the sharp one. The 4 cm
of our lamps were the choice of the scene's converter, not the game's. Since 2026-12-24 it gives every lamp 1 cm: the slits of light and the bright patch are there, and it is the quieter picture too.

Measured with the engine named above, the eye view, Radiance mode, 1920x1080 native, fixed exposure. Grain and crawling: a live film while the camera turns by 1 degree a second, against converged
pictures from the same places, six instants; in steps of 255. Time of the GPU, median, camera standing, two runs of 5 s each, alone on the machine:

| radius | grain, floor | grain, slits on the wall | crawling, floor | crawling, slits | GPU, ms |
|---|---|---|---|---|---|
| 4 cm | 4.50 | 2.71 | 0.64 | 0.51 | 19.0, 18.9 |
| 2 cm | 3.25 | 2.11 | 0.49 | 0.48 | 18.5, 18.5 |
| 1 cm | 2.46 | 1.84 | 0.38 | 0.46 | 18.5, 18.3 |

A new lamp of the engine still has 5 cm.

## Water in the scenes for Unreal

Until 2026-12-24 every picture of Twin Cascades and Mossbell Brook that Unreal made for us had water that was too dark, by our mistake: the pool of Twin Cascades 1577 nits
beside our 4908. No comparison of water from before that day counts.

- **What was wrong.** `Material.base_color` of our water is the colour of deep water: the share of the light that it sends back. The scene writer gave Unreal
  the same number as the share that is scattered, and not absorbed, each time light meets a particle. Most of what is scattered is absorbed on its way out, so far less comes back: with
  light going only up and down R = (1 - s) / (1 + s), s = sqrt(1 - w), so a share w of 0.245 sends back 0.070, and 0.29 sends back 0.085 [computed].
- **What is done now.** The writer leaves the share open, and the script in the editor refuses water without it. Before a scene with water is built, Unreal draws cards of deep
  water with eight shares beside matt cards of 0.18 and 0.5, under the scene's own sun and the template's sky. From them comes the share, for each colour, that sends back
  what ours does; what is lost per metre follows from `base_color` and `clear_depth` by the engine's own formula. Then the scene's water is drawn as a card and
  compared: more than 5 % of its brightest colour away from ours, and the scenes are not rendered.
- **State:** the steps are rehearsed with a stand-in for the editor, right and wrong water both; not yet run in Unreal.
