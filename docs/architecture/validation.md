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

Measured 2026-12-24. Grey cards (albedo 0.18, roughness 0.8) that lie level and get no sun, clear sky without clouds or haze near the ground, sun 35 degrees up, seen from 80 degrees above. The light they send up,
matte part and gloss together, times pi over the albedo, 1280x720 internal and output (path tracer 640x360, 1024 samples):

| | lux |
|---|---|
| path tracer | 7799 |
| Aether, Radiance mode | 7885 |
| Unreal 5.8.4, hardware Lumen, at its own exposure | 7790 |

All three are within 0.02 stops. (The first two are from pictures at a `SkyLight.diffuse` of 0.75, whose matte part is divided by that: light is linear in it.) The matte part alone, over roughnesses from 0.2 to 1, is 1.01 times ours in Unreal.

**Against the sky that one sees.** "Seen" is the light that five pictures of the sky (256x256) bring to a level surface, "arrives" what an empty floor of the same grey sends up without the sun's part, times pi over its albedo;
floor 160x90 (path tracer), 320x180 (Aether). The floor's own gloss is in it, so the exact quotient is not 1 but 1.105.

| | seen, lux | arrives, lux | arrives / seen |
|---|---|---|---|
| path tracer, 4096 samples, before version F | 6093 | 6736 | 1.105 |
| Aether, before version F | 6090 | 6788 | 1.115 |
| path tracer, 1024 samples, version I | 6795 | 7501 | 1.104 |

Version F brought haze near the ground and a brighter ground below the horizon. Without gloss the path tracer has 0.977, and 0.999 with the 2.2 % that the gloss takes from the matte part, so the measure holds.

**Two numbers for Unreal that stood here were wrong.** Its open ground had 5525 lux, "0.43 stops less than that sky gives; the cause in Unreal is not known". The cause was our picture: at a fixed exposure of -8 stops Unreal
cuts each ray of its bounced light at 2557 nits ([default-look.md](../research/default-look.md), 6.3, `SkyLight.diffuse`). At its own exposure the same floor has 8016 lux. That is the difference of two sunlit pictures,
3660 nits with sky light and 3201 without, so 0.4 % of the sunlit floor moves it by the 3 % that it has over the cards. Ours has 7886 there, and
7565 with the haze near the ground, which takes 4 % [M, 320x180, difference to the direct light]. So the path tracer's 7501 above, taken with haze, is no measure for Unreal's picture without.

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

## Soft edges that boil

One shadow ray a lamp and pixel says lit or not, so a soft edge is grain, and what the eye notices is that blocks of pixels change together from picture to picture. Pixels side by side now ask for points far apart on the lamp
(blue noise, `shaders/blue_noise.slang`) instead of each for a random one. Measured 2026-12-25 on the Mac mini M4, version fourteen with that change alone, Sunken Vault, seven lamps of 1 cm, Radiance mode, 1920x1080 internal and output,
seven live pictures in a row. Boiling: change of blocks of 4x4 pixels, root mean square of 255, in the most restless fifth of the picture; while the camera turns, against the same film with 16 rays a lamp. Time: GPU, direct light, median of
three turns, alone on the machine:

| view | boiling, random points | boiling, now | direct light, before | now |
|---|---|---|---|---|
| standing, counted as moving | 1.07 | 0.78 | 7.48 ms | 7.53 ms |
| turning on the spot, 20 degrees a second | 2.28 | 1.76 | 7.21 ms | 7.26 ms |

By day in a village (Mossbell, turning) it is 4.40 against 4.28, as the sun's edges are narrow [M, before the change was moved to version fourteen]. The grain has no pattern that repeats: its strongest regular beat is 1.7 times the usual
power both before and after, while points along a Hilbert curve, which calm as much, give 4.2 and show as a checkerboard of single pixels when enlarged [M]. The mean of the bounced light stays within what two runs of the same program differ by.

## Many lamps behind walls

A dungeon of closed rooms has 23 to 61 lamps, each with a range of 23.6 m, and walls hide most of them from most places. Asked for all of them, every pixel sends a ray to each. So tiles of 8 x 8 pixels remember which lamps they saw in
the last 16 to 32 pictures, and a pixel asks only for those that its tile or a neighbour knows (`shaders/direct_rays.slang`, `engine/render/src/lamp_memory.h`). A memory never says what is lit, only whom to ask, so light can be late but not wrong.
It serves shadows by rays, and is taken up from twelve lamps with shadows on (`RendererDesc::remember_lamps_from`, which only tests set). With fewer, and for suns, every pixel asks as before, and nothing of the memory exists on the GPU.

Why twelve: what it saves depends on how many lamps walls hide, and looking for them costs something always. In closed rooms it pays early; where little hides the lamps it does not [M, 2026-12-25, Mac mini M4, Radiance, 1920x1080 internal and output, median
of three turns, whole picture in ms]:

| | lamps | without | with |
|---|---|---|---|
| dungeon of closed rooms, inside | 8 | 15.67 | 13.07 |
| | 12 | 18.42 | 13.53 |
| | 16 | 21.91 | 13.67 |
| the same from above | 8 | 18.51 | 15.26 |
| | 12 | 22.31 | 15.73 |
| | 16 | 26.03 | 16.25 |
| the same, turning on the spot | 8 | 16.31 | 13.65 |
| | 12 | 18.97 | 14.23 |
| | 16 | 22.65 | 14.46 |
| Mossbell Brook by day, little hides its lamps | 6 and a sun | 26.18 | **27.63** |
| Sunken Vault, fight view, one room | 7 | 21.24 | **21.58** |
| the same, turning | 7 | 22.07 | **22.57** |

The last three were red against the limit of 0.1 ms while the memory was taken up from five lamps on (memory traffic peaked at 13, 11 and 8.1 GB/s there, over the 8 that a run may have to count; all three turns agree). With the start at
twelve they have no memory. Without and with the renderer's new value: Mossbell Brook 26.17 and 26.16 ms, the fight view 20.38 and 20.40, a village with four lamps 14.53 and 14.51 [M, traffic at most 5.5 GB/s]. Lamps that nothing hides are the worst case, and it costs there also from twelve on: Mossbell Brook by day with six more lamps in the open, so twelve and a sun, takes 31.00 ms without and **33.20** with [M, traffic at most 6.2 GB/s].

A tile looks for the lamps that it does not know with one ray each per picture, every time from another of its pixels. It asks anew
- for a lamp that is new, moved, turned, reaches further, or is lit after being dark,
- for every lamp to which the way crosses a box where something that throws shadows moved, came, went, changed its triangles or how much light it lets through, before and after. A figure is such a box in every picture that moves it. More than
  32 boxes become 32, by uniting those that lie together,
- for all lamps where it shows another surface than before: a cut, the first picture, another size, what comes in at the edge of the picture.

Up to four such lamps are asked by every pixel at once. If there are more, 256 rays of the tile are shared among them, at least 8 for each. All at once would win nothing in a fight (table below).

A single pixel asks for every lamp if the picture before showed no surface at its place in the world, or if it has just come in at the edge. For that depth and normal of one picture are kept. Depth is compared with the four samples around the
place, to half a percent of the distance and 1 cm, so that jitter does not count as uncovering. For what moves by itself one of the four must also face the same way, to 8 degrees; what throws a shadow lies in one of the boxes, and is asked about there.
Without this, a strip of floor behind a board that moves away, lit through a gap by a lamp from the side, came up to 7 pictures late: the way to that lamp crosses nothing that moved, and the tile's box already held board and floor.

Place counts, not movement: whether a lamp reaches a point does not depend on what lies there. A game had a sheet of paper under its whole board that follows the eye in steps of 5 m and throws no shadow. Every step counted as a new surface, so while
the camera turned, 75 to 79 % of all pixels asked for every lamp in 124 of 561 pictures. The light was right, but the time was not.

**What it wins**, Radiance, M4, median of three turns, ms, "without" is every lamp asked. The dungeon of closed rooms, 1920x1080 internal and output [M, memory traffic at most 5.7 GB/s]:

| | lamps | whole picture, without | with | direct light, without | with |
|---|---|---|---|---|---|
| inside | 39 | 40.16 | 16.94 | 30.92 | 7.68 |
| turning on the spot | 39 | 43.31 | 18.77 | 32.95 | 9.15 |
| inside | 65 | 62.36 | 18.75 | 52.84 | 9.40 |
| from above | 65 | 68.93 | 22.23 | 57.57 | **11.07** |

Two boards of a game with walls, furniture and figures, output 1920x1080, with the 95th percentile of the whole picture in brackets. Turning is 90 degrees a second [M, memory traffic of the CPU at most 5.7 GB/s for the inn. The halls are the middle of five runs, none of which counts by the rule: traffic was about 3 GB/s in the middle, but 8.5 to 15.0 at its highest]:

| | internal | whole picture, without | with | direct light, without | with |
|---|---|---|---|---|---|
| dwarven halls, 39 lamps, standing | 1920x1080 | 48.1 (51.8) | 25.4 (26.6) | 32.7 | 10.0 |
| dwarven halls, 39 lamps, standing | 1280x720 | 26.2 (27.0) | 16.1 (16.7) | 15.1 | 5.0 |
| dwarven halls, 39 lamps, turning | 1920x1080 | 47.4 (50.0) | 28.6 (32.8) | 31.1 | 12.2 |
| dwarven halls, 39 lamps, turning | 1280x720 | 25.8 (27.2) | 17.5 (18.4) | 14.4 | 5.8 |
| dwarven halls, 39 lamps, standing, at eye level | 1920x1080 | 58.9 (60.0) | 24.9 (25.5) | 45.7 | 11.6 |
| dwarven halls, 39 lamps, standing, at eye level | 1280x720 | 30.9 (31.4) | 15.3 (15.7) | 21.4 | 5.6 |
| inn, 49 lamps, standing | 1920x1080 | 53.4 (54.3) | 26.2 (26.8) | 37.5 | 10.2 |
| inn, 49 lamps, standing | 1280x720 | 29.3 (29.9) | 16.5 (17.1) | 17.4 | 5.0 |
| inn, 49 lamps, turning | 1920x1080 | 52.3 (55.2) | 29.3 (31.1) | 35.5 | 12.2 |
| inn, 49 lamps, turning | 1280x720 | 28.3 (30.0) | 17.9 (19.1) | 16.4 | 5.9 |

Twenty figures that walk in one room touch the way to nearly every lamp. Direct light in the dungeon with 39 lamps, 1920x1080 [M, memory traffic at most 4.1 GB/s]:

| | without | with | if every such lamp were asked at once |
|---|---|---|---|
| inside, nobody | 30.49 | 7.61 | 7.53 |
| inside, 20 stand | 28.71 | 7.07 | 7.00 |
| inside, 5 walk | 30.59 | 9.86 | 11.56 |
| inside, 20 walk | 28.26 | 14.64 | 26.42 |
| from above, 5 walk | 39.17 | 12.54 | 13.82 |
| from above, 20 walk | 38.74 | 16.82 | 27.27 |

GI and reflections go through the lamps in loops of their own, which the memory leaves alone. In that dungeon they cost, with 39 and with 65 lamps, inside: `gi.cache.bounce` 0.80 and 0.83 ms, `gi.cache.direct` 0.20 and 0.24, `gi.trace` 0.97 and 0.95,
`refl.soft` 1.15 and 1.15 [M, 1920x1080, M4]. Without any lamp the first three were 0.73, below 0.15 and 0.89 [M, version fourteen].

The aims were 8 ms for direct light with 39 lamps and 10 ms with 65, at 1920x1080. In the dungeon both are reached inside and missed while turning (9.15) and from above (11.07). On the game's boards 8 ms are missed at 1920x1080 and reached at 1280x720.
While the camera turns, the halls were to stay within 28 ms for the whole picture at 1920x1080 internal and 18 ms at 1280x720. The first is missed by a little, with 28.4 to 29.6 in the five runs, the second is held, with 17.3 to 18.0.
The 95th percentile was 30.4 to 33.6 and 18.3 to 21.0.

Pixels that ask every lamp because nothing is known of their place, 39 lamps, 1920x1080 internal: at most 0.003 % standing; 2.8 % while the camera turns at 90 degrees a second, mostly the strip that comes in at the edge (1.8 % at 1280x720); 1.0 % inside
and 0.07 % from above while twenty figures walk [M; standing and figures before place counted instead of movement].

**How it was checked** (`tests/render/lamp_memory_test.cpp`). Films of 640x360, each drawn with the memory, by a renderer that asks for every lamp, and by one whose memory never looks for anything new. No pixel may be off by more than 8 of 255 for
more than two pictures, nor all light together by more than 0.1 %. That holds in fast mode for the whole picture, and in radiance mode for direct light alone, where the same renderer draws the same film twice to the last bit. (That picture
of direct light leaves out glass, which is lit by what GI gathered too: with a clear board in it two films differed by up to 2 of 255.) The memory that never
looks has to fail in every film, or the film shows nothing. Late pixels, M4, fast mode, with eight seeds for the places that a tile looks from:

| film | late with the memory | pixels off in any picture, all eight together | most, of 255 | late if it never looks |
|---|---|---|---|---|
| a ground follows the eye | 0 | 0 | 0 | 18,023 |
| a pillar is passed | 0 | 0 | 0 | 18,186 |
| a board is taken away | 0 | 0 | 6 | 31,833 |
| a board gets other triangles | 0 | 0 | 6 | 312 |
| a board throws no shadow any more | 0 | 0 | 6 | 20,403 |
| a board is seen by the camera alone | 0 | 0 | 6 | 20,403 |
| a board becomes clear | 0 | 0 | 6 | 31,959 |
| turning about | 0 | 0 | 1 | 17,655 |
| a lamp comes over the wall | 0 | 0 | 0 | 208,744 |
| a lamp is lit | 0 | 0 | 0 | 171,472 |
| one lamp goes, another comes | 0 | 0 | 0 | 171,472 |
| a lamp reaches further | 0 | 0 | 0 | 209,551 |
| a lamp is carried through the hall, behind the wall and back | 0 | 0 | 0 | 106,077 |
| a board goes from the slit, the lattice and the keyhole | 0 | 0 | 0 | 15,219 |
| the door, inside | 0 | 0 | 1 | 6,695 |
| the door, from above | 0 | 0 | 3 | 2,255 |
| the runner, inside | 0 | 0 | 4 | 3,547 |
| a cart, from above | 0 | 0 | 2 | 1,276 |
| a figure bends away | 0 | 0 | 0 | 3,605 |
| a plate slides and a card swings | 0 | 0 | 0 | 2,710 |
| a plate slides and a card swings, without shadows | 0 | 17 | 11 | 2,678 |

Three more films ran with the one seed of a normal run, 0 late in each: walking from room to room (52,090 late if it never looks), another room and then another size (187,427), and lamps that become twelve, eleven and twelve again while the film
runs (31,258). With eleven lamps the renderer takes as many bytes and draws the same pictures as one that never takes the memory up. The picture in which the twelfth lamp comes asks for all of them, looks
for them too, so it alone is slower: 15.2 to 15.8 ms before it, 18.4 to 19.2 in it, 13.7 to 14.0 in the next, six times out of six; without the memory twelve lamps take 16.4 [M, dungeon of closed rooms, inside, Radiance, 1920x1080 internal and output, traffic at
most 4.1 GB/s]. The picture in which a lamp goes again costs no more than those after it. Single slow pictures elsewhere, up to 20 ms, come with and without the memory.

**What is left in a thick fight.** Twenty figures walk and sway in one room of the dungeon with 39 lamps, 100 pictures of 1920x1080 in fast mode, against every lamp, two seeds. Inside at most 6 pixels of two million are off by more than 8 of 255 in any
picture, and none for more than two pictures. From above at most 28, and one single pixel for three pictures [M].

**The whole picture in radiance mode** cannot be held against one other: GI does not gather the same twice, not even in two new renderers (presumably because rays that run side by side take their places in its cache in another order each time). So
eight films with the memory are held against eight without, drawn by turns: the middle one of the 64 pairs across may have a tenth more late pixels than the middle one of the 28 pairs without the memory, and light may differ by 0.1 %, or by twice the
standard deviation of the films without it. `AETHER_LONG=1 render_tests -sf="*lamp_memory_test*"` does that; a normal run says that it is left out. Result of 2026-12-25, for the films in which three pairs against six had been red, before the last
three changes. Two of those bring the memory closer to asking every lamp (hidden surfaces, four lamps at once). The third lets fewer pixels ask (place instead of movement), and rests on the exact films alone:

| film | late pixels, middle: without | with | across | light, with against without | |
|---|---|---|---|---|---|
| a door opens, from above | 1916 | 2010 | **2721** | -0.02 % | **red**, judged as chance, see below |
| walking from room to room | 0 | 0.5 | 0 | -0.01 % | passes |
| another room, then another size | 1495 | 1344 | 1185 | -0.03 % | passes |
| a figure bends away | 14 | 2 | 10.5 | +0.04 % | passes |

The door is chance, shown by black direct light and by what GI takes in. GI and reflections read depth, normals, albedo, surface and motion, the view and the ray scene (`GiSurfaces` and `GiInputs` in `realtime.h`, bound in `RealtimeGi::record` and
`Reflections::record`), and neither direct light nor the memory. And with direct light painted black, eight films against eight, bounced light alone shown, it stays the same: +0.08 % at a standard deviation of 0.27 %, 47,114 late pixels across
against 49,020 within. Of all ways to divide the sixteen films of the door into two groups, 4.6 % give as large a ratio as 2721 to 1916, and 33 % more than the tenth allowed.

In three films the renderer without the memory goes one of two ways by itself, up to 4 % apart in light: a runner seen from inside, a lamp carried behind a wall, a lamp that comes over the wall. There this comparison can tell nothing; it is to be
made up for when GI gathers alike.

**What is left.** A tile with one corner whose place was not seen before asks every lamp for all its 64 pixels, though the pixels that were seen need not; that, and the strip that comes in at the edge of the picture, is most of what turning still costs.

**Limits.** Where more than four lamps may come into sight of a tile at once and one of them reaches only a few of its pixels, those can be late by a picture. Many things that move at once become few boxes and those large, so more tiles look
for more lamps. Memory on the GPU at 1920x1080: 8.3 MB for depth and normal and 2.8 MB (up to 32 lamps), 3.8 MB (up to 64) or 4.7 MB (up to 96) for the tiles [calculated]. Not run on DX12: the shader compiles for it, nothing more (unvalidated).

## Raw pictures of Unreal need its own exposure

Unreal cuts light by the exposure it is drawn at: each ray of the bounced light at 10 over the exposure, so at 2557 nits at -8 stops, our setting until 2026-12-24, and at 107,986 at the -13.4 that it chooses for a new
project by day. A picture taken too bright is therefore not the same light with another factor. What counts is taken at the exposure that the view gets by itself, once more five stops darker as a check, and with the brightest
light in it beside the limit. The two agree within 0.03 stops (median of blocks, darkest third of the picture) [M, five outdoor views, 2026-12-24]. Every raw number of Unreal's shade by day from before that evening is too low.

## The new project by day beside Unreal

Measured 2026-12-24, raw pictures in nits without lens effects, 1920x1080 internal and output, Radiance mode, `SkyLight.diffuse` 1, against Unreal 5.8.4 with hardware Lumen at its own exposure and a sun as strong as ours; path tracer
640x360, 1024 samples. Stops against Unreal.

Clear sky, no haze near the ground:

| place | Unreal | path tracer | Aether | path tracer, stops | Aether, stops |
|---|---|---|---|---|---|
| floor in the sun | 3586 | 3691 | 3663 | +0.04 | +0.03 |
| post's shade, tip | 467 | 509 | 497 | +0.12 | +0.09 |
| post's shade, middle | 435 | 479 | 475 | +0.14 | +0.13 |
| post's shade, at its foot | 389 | 441 | 443 | +0.18 | +0.19 |
| floor between box and ball | 305 | 319 | 326 | +0.06 | +0.09 |
| floor between ball and gold post | 388 | 488 | 592 | +0.33 | +0.61 |
| white ball, side to the gold post | 2448 | 4003 | 4164 | +0.71 | +0.77 |
| red box, shaded side | 833 | 855 | 919 | +0.04 | +0.14 |

Default sky, clouds and haze. Ours is the mean of nine places 1.5 km apart, so under other clouds each time; Unreal, at three of them, is the same within 1 %:

| place | Unreal | Aether | stops | lowest, highest |
|---|---|---|---|---|
| floor in the sun | 3794 | 3813 | +0.01 | -0.04, +0.07 |
| post's shade, tip | 657 | 625 | -0.07 | -0.33, +0.20 |
| post's shade, middle | 607 | 579 | -0.07 | -0.29, +0.15 |
| post's shade, at its foot | 516 | 527 | +0.03 | -0.17, +0.22 |
| floor between box and ball | 411 | 382 | -0.11 | -0.29, +0.14 |
| floor between ball and gold post | 515 | 662 | +0.36 | +0.22, +0.52 |
| white ball, side to the gold post | 2727 | 4137 | +0.60 | +0.56, +0.67 |
| red box, shaded side | 911 | 946 | +0.05 | -0.01, +0.15 |

The colour of the shade, red to green to blue: 0.54 : 1 : 1.96 in ours and 0.58 : 1 : 1.74 in Unreal under the clear sky, 0.76 : 1 : 1.59 and 0.76 : 1 : 1.46 with clouds. Ours is a little bluer, as its sky is.

**Where Unreal leaves light out.**

- *Gloss of rough surfaces at flat angles.* Black and metal cards of nine roughnesses, clear sky, no sun, the reflected light in Unreal over that in our path tracer:

  | seen from | card | 0.2 | 0.3 | 0.4 | 0.5 | 0.6 | 0.7 | 0.8 | 0.9 | 1.0 |
  |---|---|---|---|---|---|---|---|---|---|---|
  | 8 degrees | black | 0.74 | 0.68 | 0.51 | 0.52 | 0.58 | 0.62 | 0.62 | 0.61 | 0.60 |
  | 16 degrees | black | 0.78 | 0.72 | 0.61 | 0.58 | 0.63 | 0.68 | 0.67 | 0.66 | 0.64 |
  | 35 degrees | black | 0.84 | 0.78 | 0.81 | 0.74 | 0.77 | 0.80 | 0.79 | 0.77 | 0.77 |
  | 80 degrees | black | 0.93 | 0.90 | 0.93 | 0.93 | 0.94 | 0.99 | 0.93 | 0.89 | 0.88 |
  | 16 degrees | metal | 0.82 | 0.80 | 0.70 | 0.70 | 0.72 | 0.72 | 0.64 | 0.58 | 0.53 |
  | 80 degrees | metal | 0.93 | 0.90 | 0.91 | 0.89 | 0.86 | 0.83 | 0.69 | 0.56 | 0.45 |

  Seen flat, Unreal loses a fifth to a half, most near a roughness of 0.4 to 0.5; from above a tenth, but rough metal half. It fits roughly that from 0.4 on it takes the matte light times the surface's reflectance, which is
  the same in all directions and so lacks the bright sky near the horizon. That is our reading of the numbers; Epic's public texts that we found do not say it. Ours is within 0.85 to 1.09 of the path tracer on all these cards.
  This explains the post's shade: it is seen at 15 degrees, where a floor of roughness 0.8 has 94 nits of gloss in Unreal and 139 in the path tracer. Without those 46 nits the path tracer would have 433, Unreal has
  435. Under the default sky the same sum leaves 0.03 stops.
- *Light from metal.* The gold post throws orange light on the ball and the floor beside it, in ours and in the path tracer; in Unreal hardly.

**Where ours is off.** The floor between ball and gold post is 0.28 stops brighter than in the path tracer (0.25 with clouds): the GI takes metal for a matte surface (`radiance.md`). The box's narrow shaded side is 0.10 brighter
(0.16 with clouds). All else in the picture is within 0.06.

**The box's shaded side** [measured, clear sky, no haze, Radiance at 1920x1080 internal and output, path tracer 640x360]. Red light, ours over the path tracer's:

| scene and view | today | without the gloss of what GI rays hit |
|---|---|---|
| box alone, its side seen straight on | 1.08 at every height | 0.96 to 0.97 |
| box alone, main view (8 degrees, 10 pixels wide) | 1.05 to 1.08 | 0.93 to 0.95 |
| with ball and post, main view, upper to lower | 1.05 to 1.21 | 0.97 to 1.07 |
| with ball and post, past the ball (26 degrees) | 1.02 to 1.13, one place 1.18 | not taken |

- *The gloss.* The GI adds a surface's gloss to its matte colour and so sends it out evenly. The sunlit floor's really goes on the way the sun shines, away from the box. About a third of it belongs on the box, so leaving it out is no
  answer. It is likely the same on other sides turned away from the sun above sunlit ground.
- *The rise towards the floor* comes with the ball and is mostly a matter of the narrow strip: seen less flat it is half as large. Cells of 6 instead of 25 cm take it from 1.19 to 1.14. The filter between probes and the rays guided by
  light change it by less than 2 %. What the rest is, we do not know. No light leaks in at the foot: the floor there is within 3 % of the path tracer's.

## Ekadia by day beside Unreal, place by place

Measured 2026-12-24, raw pictures in nits without lens effects, 1920x1080 internal and output: ours in Radiance mode with the defaults, so `SkyLight.diffuse` 1 and a `SkyLight.cloud_cover` of 0.16, 256 pictures; Unreal
5.8.4 with hardware Lumen at its own exposure, the sky, haze and clouds of its Basic level and the scene's sun. The last column is in stops against Unreal. The small shadows have rows of their own, because means over large
areas hide them.

| view, place | | Unreal | red : green : blue | Aether | red : green : blue | stops |
|---|---|---|---|---|---|---|
| Mossbell, eye: path | sun | 4068 | 1.84 : 1 : 0.48 | 4255 | 1.83 : 1 : 0.51 | +0.07 |
| grass | sun | 2809 | 0.49 : 1 : 0.32 | 2940 | 0.50 : 1 : 0.36 | +0.07 |
| wall of the mill | shade | 1737 | 0.96 : 1 : 0.80 | 1981 | 0.87 : 1 : 0.86 | +0.19 |
| **path in a figure's shadow** | small shadow | 495 | 1.32 : 1 : 0.81 | 536 | 1.33 : 1 : 0.86 | +0.11 |
| **grass in a figure's shadow** | small shadow | 338 | 0.45 : 1 : 0.58 | 375 | 0.47 : 1 : 0.62 | +0.15 |
| Twin Cascades, eye: boulder right of the fall, top | sun | 1456 | 1.09 : 1 : 0.85 | 1549 | 0.96 : 1 : 0.93 | +0.09 |
| boulder at the left, top | sun | 2923 | 1.36 : 1 : 0.75 | 3054 | 1.28 : 1 : 0.79 | +0.06 |
| pale rock | sun | 2294 | 1.16 : 1 : 0.79 | 2552 | 1.07 : 1 : 0.84 | +0.15 |
| sand | sun | 17383 | 1.43 : 1 : 0.44 | 17942 | 1.38 : 1 : 0.47 | +0.05 |
| cliff at the right | shade | 760 | 0.99 : 1 : 1.02 | 857 | 0.88 : 1 : 1.06 | +0.17 |
| sand under the left cliff | shade | 1292 | 1.08 : 1 : 0.71 | 1432 | 0.94 : 1 : 0.80 | +0.15 |
| **boulder right of the fall, front** | shade, at the pool | 1045 | 1.29 : 1 : 0.71 | 928 | 0.54 : 1 : 1.01 | -0.17 |
| **boulder at the left, side** | shade, at the pool | 760 | 1.53 : 1 : 0.68 | 821 | 0.59 : 1 : 0.92 | +0.11 |
| Twin Cascades, close: **boulder, front** | shade, at the pool | 1595 | 1.42 : 1 : 0.55 | 1039 | 0.57 : 1 : 0.90 | -0.62 |
| cliff | shade | 772 | 0.97 : 1 : 1.04 | 854 | 0.86 : 1 : 1.09 | +0.15 |
| Twin Cascades, above: path | sun | 3184 | 1.73 : 1 : 0.53 | 3366 | 1.70 : 1 : 0.54 | +0.08 |
| cliff in the middle | shade | 611 | 0.89 : 1 : 1.16 | 627 | 0.77 : 1 : 1.28 | +0.04 |

Away from the pool ours is 0.04 to 0.19 stops brighter everywhere, in the shade as in the sun, and a little bluer. Our path tracer was compared with ours at a `SkyLight.diffuse` of 0.75 in the same views: there the shade of the two is
within 0.10 stops.

**The boulders at the pool are turquoise in ours and beige in Unreal, and ours is right.** The same view again with the pool changed, front of the boulder right of the fall (close; ours at a `SkyLight.diffuse` of 0.75):

| | nits | red : green : blue |
|---|---|---|
| ours | 921 | 0.56 : 1 : 0.86 |
| ours, water made black | 538 | 1.02 : 1 : 0.97 |
| ours, no water, so dry sand in the sun | 1908 | 1.47 : 1 : 0.50 |
| Unreal, with its water | 1595 | 1.42 : 1 : 0.55 |

So all of the turquoise is light from the pool, and Unreal's rock is lit as if the pool were dry sand, though its water is turquoise to the eye. The pool is not too bright: it sends back 0.02 to 0.03 of the red, 0.20 to 0.23 of the green and
0.22 to 0.26 of the blue in ours, and as seen 0.01 to 0.03, 0.16 to 0.23 and 0.18 to 0.25 in Unreal. The falls and the surface of the water are not to be compared at all: Unreal has a plain stand-in there, without waves and foam.

**A scene keeps what it was saved with.** Mossbell held clouds of 0.5, the engine's default until 01:55 that day, and its shadows were half a stop too bright for that alone. Since then a scene holds only what differs from the defaults
([scene-core.md](scene-core.md)).

**On the screen**, both with their own automatic exposure and all effects, compared in blocks of 40 pixels (distance in OKLab; Unreal's close view 1280x720, enlarged):

| view | median | 90 % of the blocks | over 0.10 | of these sky |
|---|---|---|---|---|
| Mossbell, eye | 0.015 | 0.091 | 9 % | 111 of 114 |
| Twin Cascades, eye | 0.026 | 0.133 | 15 % | 121 of 199 |
| Twin Cascades, close | 0.028 | 0.147 | 16 % | none in view |

In Mossbell everything but the sky is at a median of 0.012, and 90 % of it below 0.031. What separates the two most, worst first, without the falls and the pool, which cannot be compared:

1. *The boulders at the pool*, 0.65 stops darker and turquoise, distance 0.12 (close). Ours is right, see above. It stays.
2. *The clouds*, up to 0.23: other places and another shape. In the backlog, with their even spread.
3. *Small cast shadows in Mossbell*: a figure's shadow is 0.34 stops brighter on the path and 0.46 on the grass, though its light is only 0.11 and 0.15 brighter, and sunlit ground beside it 0.07 to 0.12 darker. The rest is made between the light
   and the picture. In the shade of Twin Cascades it does not show (+0.04 to +0.12). The cause was `local_exposure`, see below.

### What local exposure takes for an area

Both engines bring an area closer to middle grey by a fifth of the stops between. Ours found areas with a filter that follows their borders, so a figure's shadow on a sunlit path was an area of its own and was lifted. Unreal takes 0.6 of a blurred
brightness into the mix (`local_exposure_blurred_luminance_blend` of a new camera in 5.8.4, read with the editor's Python; its `kernel_size_percent` is 50). How wide that is was measured 2026-12-25 from two of its pictures of
Mossbell, with 0 and with 1 of it: the shown picture is computed from Unreal's own raw light, with Gaussians of different widths (standard deviation as a share of the picture's width) on the stops of the light, and held against the one it made. 1920x1080,
even blocks of 8x8 pixels, half of the middle 68 % of the errors in stops:

| Gaussian | Mossbell, all of it | 1 against 0 (root mean square) | Mossbell, 0.6 as by default | Twin Cascades, 0.6 as by default |
|---|---|---|---|---|
| none, as before | | 0.242 | 0.066 | 0.063 |
| 0.02 | 0.061 | 0.136 | 0.046 | 0.051 |
| 0.04 | 0.034 | 0.065 | 0.025 | 0.036 |
| **0.05** | 0.028 | 0.056 | 0.022 | 0.034 |
| 0.06 | 0.032 | 0.059 | 0.023 | 0.034 |
| 0.08 | 0.043 | 0.072 | 0.029 | 0.044 |
| 0.16 | 0.061 | 0.106 | 0.047 | 0.107 |

Twin Cascades was not used to find the width. The figure's shadow on the path is off by +0.38 stops without the blur and by +0.08 with it, the grass in that shadow by +0.42 and +0.03. With none of it in the mix our filter comes to
Unreal's picture within 0.030, so the filter that follows borders can stay as it is.

In the engine (measured 2026-12-25; radiance mode, 1920x1080 internal and output, 256 pictures, against the pictures of Unreal's session 12 at its own exposure; OKLab distance over blocks of 40x40 pixels, median):

| View | Without the blur | 0.6 of it, the default |
|---|---|---|
| Mossbell, eye level | 0.0251 | 0.0238 |
| Twin Cascades, eye level | 0.0386 | 0.0349 |
| Twin Cascades, close | 0.0349 | 0.0325 |

The figure's shadow on Mossbell's path was 0.54 stops brighter than Unreal's and is now 0.29. Of these, 0.13 come from the light itself (the raw light of both engines sent through the same computed picture; it is 0.11 brighter in ours before that),
0.08 are what the calculation above leaves over, and 0.08 are not explained. On the M4 the blur adds at most 0.025 ms at 1920x1080 (vault and Mossbell, both modes, four turns of 100 pictures each against version twelve).

What the blur leaves behind: sunlit surfaces moved up by as much as 0.05 stops against Unreal, at its exposure. Mossbell's path went from +0.01 to +0.07, the pale rock of Twin Cascades from +0.09 to +0.14 at eye level and from +0.02 to +0.07 close,
its sand from 0.00 to +0.04 and from +0.01 to +0.02. **It is not the order of exposure and local exposure.** Unreal seems to measure the exposure after local exposure: from 0 to 1 of the blur its exposure in Mossbell moves by -0.042 stops, where measuring
before would give 0 and measuring after -0.040 (one scene). Ours measures before. What measuring after would do to ours was calculated from its raw light (radiance mode, 1920x1080, 256 pictures; no pictures were taken at the new exposure):

| View | The exposure would move by, in stops (above 0: a darker picture) |
|---|---|
| Mossbell, eye level | +0.031 |
| Twin Cascades, eye level | +0.010 |
| Twin Cascades, close | -0.024 |

So it cannot take 0.05 stops off both scenes, and close it would add to them. The order stays as it is.

## Leaves that Unreal draws black

In Mossbell some plants are nearly black in Unreal and green in ours: birches, bushes made of leaves, some wildflowers. Many stand in the sun; it is not a matter of shade. In Twin Cascades it is the same, but weaker
(such leaves in the sun, seen from above: 671 nits in Unreal, 1772 in ours). Firs and round trees look alike in both. Ours is right, and the cause is in the models, not in Lumen.

- **The models:** all normals of these leaves are set by hand and point upwards, which lights a crown softly. But on 76 to 81 % of the leaves' area (wildflower: 65 %) the triangle's front looks the other way.
- **Unreal** goes by the triangle's front: seen from above it takes such a leaf for its back and turns the normal into the ground. Its buffer has exactly the opposite of our normal there, cosine -1.000 [M]. A leaf
  in the sun goes black, and one in the shade is lit as if in the sun.
- **Ours** turns the normal to the side that the eye sees (`shaders/geometry.slang`), whatever the front is. The path tracer has the same rule, so it cannot decide; for this it was built once more with no stored
  normals at all, every leaf lit by its real direction.

Mean luminance in nits, only blocks that are wholly leaf with opposite normals, and wholly in the sun or in the shade [M, 2026-12-24; ours Radiance mode and Unreal 5.8.4 with hardware Lumen, 1920 x 1080 internal and output,
path tracer 1280 x 720, 512 samples]:

| Mossbell | blocks | path tracer, real direction | Aether | Unreal |
|---|---|---|---|---|
| eye level, in the sun | 219 | 6680 | 6119, -0.13 stops | 154, -5.4 stops |
| eye level, in the shade | 263 | 990 | 592, -0.74 | 2999, +1.60 |
| from above, in the sun | 139 | 3689 | 4472, +0.28 | 92, -5.3 |
| from above, in the shade | 15 | 493 | 412, -0.26 | 160, -1.6 |

These pictures are from before the evening of 2026-12-24: ours at a `SkyLight.diffuse` of 0.75, Unreal's with the ray limit. Its numbers in the shade are therefore too low and not to be used, and ours would be brighter now. The cause, the
fronts of the triangles, was read from Unreal's buffer of normals and does not depend on that.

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
