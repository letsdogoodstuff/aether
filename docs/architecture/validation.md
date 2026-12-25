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
| Unreal 5.8, hardware Lumen, its sun made as strong as ours | 6743 | 5525 | 0.819 |

The rows from before version F (captured 2026-12-24, 01:28 and 02:02) are without the haze near the ground, and with `SkyLight.diffuse`
at 1 where it is 0.75 since. Those of version I (14:11) are as Aether is by default, with the haze, but for the clouds, which are
off in all rows; Unreal's row has no fog. Its sun was 1.067 times as strong as ours in those pictures (121920 lux above the air instead of 114220, a factor from an
older air of ours), so 7198 and 5898 lux were measured, and the row has them divided by that. With
`SkyLight.diffuse` at 1 the path tracer has 7501 lux and 1.104 in version I, so the haze changes the sky and not the quotient.

Aether is within 1 % of the path tracer in both. Unreal shows a sky as bright as ours in version I, within 0.02 stops (0.15 brighter than ours before version F), and lights the
ground with 0.43 stops less than that sky gives, ours with 0.35 stops less; the cause in Unreal is not known. Without gloss the path tracer has 0.977, and 0.999 with the 2.2 % that the gloss takes from the matte part, so the measure holds.

## What the path tracer leaves out on smoothed surfaces

On surfaces whose normals are smoothed or set by hand the path tracer is too dark, and Aether looks too bright beside it. Such a normal asks for
light from directions that lie below the real triangle. `evaluate` and `sample_direction` in `path_trace.slang` give nothing for those and put
nothing in their place, so that light is missing. Aether's rays do start there. This is no fault of the bounced light.

Measured 2026-12-24, Mossbell without clouds, haze and fog, only what lies in the shade, all light, mean luminance in nits. Path tracer 640x360,
1024 samples; Aether 1920x1080 internal and output, Radiance mode, 64 pictures. "Real shape": the same picture with every surface lit by the
normal of its triangle, in both programs; there nothing can be lost.

| surfaces in the shade | path tracer, smoothed -> real shape | missing | Aether, smoothed -> real shape | Aether / path tracer |
|---|---|---|---|---|
| flowers (normals set by hand) | 306 -> 448 | 32 % | 424 -> 469 | 1.39 -> 1.05 |
| normal over 60 degrees off, close view | 212 -> 301 | 30 % | 306 -> 325 | 1.44 -> 1.08 |
| the same, wide view | 275 -> 325 | 15 % | 374 -> 387 | 1.36 -> 1.19 |
| dark needles of the fir | 54 -> 65 | 17 % | 69 -> 70 | 1.27 -> 1.08 |
| 30 to 60 degrees off, close view | 226 -> 243 | 7 % | 252 -> 253 | 1.11 -> 1.04 |
| the same, wide view | 368 -> 385 | 4 % | 426 -> 423 | 1.16 -> 1.10 |
| up to 3 degrees off, both views | 358 and 529 -> the same | 0 % | 371 -> 370, 550 -> 549 | 1.04 -> 1.03, 1.04 -> 1.04 |
| all of the shade, close view | 317 -> 323 | 2 % | 334 -> 334 | 1.05 -> 1.03 |
| all of the shade, wide view | 520 -> 523 | 0.6 % | 551 -> 548 | 1.06 -> 1.05 |

The real shape also turns the surface a little; how much that does shows in Aether's own column. So compare foliage, flowers and round things of
few triangles with the path tracer by their real shape, or leave them out. Unreal is dark on them too: 0.67 to 0.77 of the path tracer over 60
degrees, in pictures scaled to the same sunlit wall.

What is left there with the real shape, on everything in the shade: Aether 3.5 to 5 % brighter (matte part 3 to 4 %, gloss 7 to 12 %), 20 % on the
knight's dark armour in the wide view, 1 to 9 % on dark surfaces whose normals are right. The cause is not known. Each of these was run and changes
the whole shade by 1.5 percent points or less: all gloss by rays, the sun computed exactly at every hit, the sun's gloss at hits with its true shape,
cells of twice and half the size, no normal maps and no occlusion textures, the finest texels at every hit, 512 pictures instead of 64. The surfaces'
colours agree, and in the sun the gloss without the sun's own part agrees within 2 %. One known difference was in all of these runs: in the path
tracer the river stops 30 % of the sun on its way to the bottom, in the game nothing.

## Light from a pool

What water sends to the wall beside it. Before, rays met level water at an opacity of 0.3 however deep it was, in Aether and in the path tracer, and
took what it mirrors for evenly scattered light. Measured 2026-12-24: a pool of 8 x 8 m with sand below it (0.6, 0.5, 0.35), water of (0.012, 0.245,
0.29) with a clear depth of 2.5 m, a sun of 100,000 lux, a black sky, and a wall in its own shade, between 0.5 and 2.5 m above the water. Aether
in Radiance mode, 320x180 internal and output, 96 pictures; path tracer 2048 samples. Stops above a closed form with one bounce and nothing that
mirrors (`water_light_test.cpp` has it as well); the pool without water shows what the other bounces add, so that is the goal.

| depth | without water, path tracer and Aether | path tracer, before -> now | Aether, before -> now |
|---|---|---|---|
| 0.1 m | +0.10, +0.09 | +0.16 -> +0.14 | +0.71 -> +0.11 |
| 0.3 m | +0.10, +0.08 | +0.42 -> +0.12 | +0.98 -> +0.08 |
| 1 m | +0.10, +0.09 | +0.56 -> +0.08 | +1.12 -> +0.04 |
| 3 m | +0.10, +0.10 | +0.13 -> +0.08 | +0.62 -> +0.03 |

Not there, or not right yet:
- Light patterns of the sun (caustics), through water or off it. The sun and lamps light the bottom as if it were dry; that is the look of the game.
- Water that glows and water on figures: as before, by chance at an opacity of 0.3 however deep it is.
- Rays that start below the surface: 0.3 of them stop at it, whatever the depth.
- Of several level waters in line rays see only the first. They see no foam and no waves on level water.
- In the mirror of water that a ray meets there is only the open sky, not what stands around it. The path tracer has that, but with the
  roughness of the material, 0.5 by default, where the eye sees smooth waves.

**The foot of a rock in a pool** had an orange band, some centimetres high: screen probes on the rock below the surface find the bright bottom right
beside them, without water between, and pixels above the surface on the same plane took their light. Now water parts them. A wall that goes on down to
the bottom of the pool above, the strip from 0 to 10 cm over the surface, in nits of red, green and blue (2026-12-24, Radiance mode, 96x96 internal and
output, 96 pictures; one probe stands for 4.3 cm):

| depth | path tracer | before | now |
|---|---|---|---|
| 0.3 m | 31 373 346 | 167 468 412 | 34 384 359 |
| 1 m | 22 152 178 | 140 254 251 | 25 164 193 |

What is left is not the water's: light changes there within centimetres, and one probe stands for 4 cm. A wall on dry ground has the same error, in stops
over the path tracer:

| one probe stands for | dry ground | 0.3 m of water | 1 m of water |
|---|---|---|---|
| 12 cm | +0.56 | +0.27 | +0.61 |
| 4.3 cm, as at 1080 lines and 45 degrees from 3.5 m away | +0.17 | +0.06 | +0.11 |
| 2.1 cm | +0.09 | +0.05 | +0.07 |

In Twin Cascades, two rocks beside the fall and the wall behind them, seen from 5.6 to 7.8 m away (2026-12-24, Radiance mode, 960x540 internal and
output, 256 pictures, against 4096 samples): brightness within 0.05 stops of the path tracer in all four patches, and green over red 2.54, 2.00, 1.22
and 1.17 against 2.42, 1.96, 1.21 and 1.13. So their teal is the light of the pool, which Unreal's picture of the same view does not have.

**The tint of shallows is a look, not physics.** `through_water` reads from the colour of deep water how far each colour goes, and so takes more red
than water does: of red, green and blue the water above leaves 4, 83 and 86 % after 10 cm. This leaves 83, 85 and 86 %, and the same after 1 m but
for red (16 instead of 0 %) and green (20 instead of 16 %):

    murk = 3.912 / clear_depth, share = max(deep / its largest channel, 0.05), taken = murk (1 / share - 1), per metre
    taken.g = min(taken.g, taken.b), taken.r = min(taken.r, taken.g)      what is dissolved takes the more of a colour the bluer it is
    taken += (0.2644, 0.0565, 0.0098)                                     pure water at 610, 550 and 460 nm
    left = exp(-(taken + max(murk - the least of taken, 0)) way)

Sources: [Pope and Fry 1997](https://omlc.org/spectra/water/data/pope97.txt) for pure water,
[absorption by dissolved matter](https://pmassicotte.github.io/dom-optic/mathematical-formulation-of-absorption-spectra.html). Tried on 2026-12-24 at
the pool of Twin Cascades and the brook of Mossbell, for the eye and the rays alike (Radiance mode, 1920x1080 internal and output): the edge of the water
looks like wet sand, and shadows over shallows turn from blue-green to grey-brown. The game's look is turquoise right up to the bank, so the tint stays.
A setting for it would go through the scene, the renderer, the ray scene and the path tracer (12 source files), so there is none.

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
engines within 9 % per patch, everything together within 6 %. Both lack the mirrored flames that the path tracer of that day
showed on rough walls, up to 1.73 of 7.11 nits; it no longer does, see "Flames in rough walls".

Time per picture: Lumen 48.8 ms from above and 45.1 ms at eye level at 100 % resolution (30.8 and 28.8 ms with its default
upscaling), Aether 21.8 and 19.8 ms.

### Flames in rough walls

A torch is a lamp and a flame that is only seen (`emissive_lights` off). A rough wall spreads the mirrored flame so far that it is light, and the lamp's
highlight is that light already. The renderer leaves the flame out there, since its rays find such a glow and its probes do not. The path tracer mirrored it in
every surface and so counted the torch twice. Since 2026-12-24 it has the renderer's rule: what is only seen fades out of the gloss from roughness 0.35 on and is gone
at 0.5. Unreal 5.8 mirrors the flame on top of the lamp, as our path tracer did: measured the same day in the same view and with the same settings, once with and
once without the nine surfaces of the flames, lamps unchanged. The Sunken Vault, eye view, nits; path tracer 640x360 with 1024 samples, Aether in Radiance mode:

| place | Unreal, with -> without flames | path tracer, before -> now | Aether |
|---|---|---|---|
| wall beside the lamp | 13.135 -> 8.565 | 13.20 -> 8.80 | 8.91 |
| wall below the lamp | 1.257 -> 1.125 | 1.108 -> 0.980 | 0.981 |
| floor | unchanged | 0.530 -> 0.510 | 0.507 |
| pedestal | unchanged | 0.305 -> 0.298 | 0.348 |
| a wall far away | 0.641 -> 0.643 | 0.672 -> 0.654 | 0.653 |

So beside a torch Unreal is brighter than ours by its mirrored flame, 4.57 of 13.14 nits, and that is meant: our rule counts the torch once. It needs a lamp as bright as
its flame. The candles' flames are brighter than their lamp, so there light is missing (`backlog.md`).

The second rule that the path tracer took over: lamps and the sun shine through everything that casts no shadow, not only through the glass of lamps. A falling sheet of
water stopped its share of the sun there and nothing in the game, and a wall behind one was 20 % darker.

What this moves in the references (mean of red, green and blue, now / before): vault at eye level 0.973, 0.972, 0.878, from above 0.981, 0.974, 0.968, single
blocks of it by up to -1.84 stops; Twin Cascades at eye level 1.002, blocks behind the falling sheet by up to +0.62 stops; Mossbell not at all. Aether against the new ones:
0.990, 0.990, 0.991 and 0.994, 0.995, 0.996 in the vault. Tables above and below that name an older day are measured against the old rule.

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

A new point or spot light of the engine has 1 cm too, since the same day (5 before; Unreal's has 0).

## Leaves that Unreal draws black

In Mossbell some plants are nearly black in Unreal and green in ours: birches, bushes made of leaves, some wildflowers. Many stand in the sun; it is not a matter of shade. In Twin Cascades it is the same, but weaker
(such leaves in the sun, seen from above: 671 nits in Unreal, 1772 in ours). Firs and round trees look alike in both. Ours is right, and the cause is in the models, not in Lumen.

- **The models:** all normals of these leaves are set by hand and point upwards, which lights a crown softly. But on 76 to 81 % of the leaves' area (wildflower: 65 %) the triangle's front looks the other way.
- **Unreal** goes by the triangle's front: seen from above it takes such a leaf for its back and turns the normal into the ground. Its buffer has exactly the opposite of our normal there, cosine -1.000 [M]. A leaf
  in the sun goes black, and one in the shade is lit as if in the sun.
- **Ours** turns the normal to the side that the eye sees (`shaders/geometry.slang`), whatever the front is. The path tracer has the same rule, so it cannot decide; for this it was built once more with no stored
  normals at all, every leaf lit by its real direction.

Mean luminance in nits, only blocks that are wholly leaf with opposite normals, and wholly in the sun or in the shade [M, 2026-12-24; ours Radiance mode and Unreal 5.8.4 with hardware Lumen, 1920 x 1080 internal and output,
from the second run of session 8; path tracer 1280 x 720, 512 samples]:

| Mossbell | blocks | path tracer, real direction | Aether | Unreal |
|---|---|---|---|---|
| eye level, in the sun | 219 | 6680 | 6119, -0.13 stops | 154, -5.4 stops |
| eye level, in the shade | 263 | 990 | 592, -0.74 | 2999, +1.60 |
| from above, in the sun | 139 | 3689 | 4472, +0.28 | 92, -5.3 |
| from above, in the shade | 15 | 493 | 412, -0.26 | 160, -1.6 |

What is left in ours comes with the normals set by hand; the path tracer with our rule is within 0.4 stops of ours everywhere. Nothing is changed. Before Unreal is started again with plants, the scene writer should turn the
triangles whose front looks against their normals, or its leaves say nothing about Unreal's light.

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
- **State:** run in Unreal 5.8.4 on 2026-12-24 [M, 1280 x 720, hardware Lumen beside Radiance mode, flat colour over a matt card in the same picture]. The shares it found are 0.035,
  0.758 and 0.897. Deep water then sends back 0.0119, 0.2280 and 0.2704 there and 0.0118, 0.2268 and 0.2696 here, 0.4 % apart. Over a bottom of 0.5 in 1 m of water they are 12 %
  apart, because Unreal shows hardly any of the bottom. With this water the two pictures of Twin Cascades can be compared.
