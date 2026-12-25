# Clouds: costs, how they enter the light, and a first version

The thick layer is in the engine since 2026-12-23, on in every scene with the computed sky; see "In the engine" below. The spike came first, and its
numbers are kept as they were. Labels: [S] sourced, with the page of the source; [E] estimate; [M] measured on the M4; [C] read in our code. Only public talks,
papers and documentation were used. Target: 1920 x 1080 on the M4 with 10 GPU cores, at most 1 ms.

## What others paid

| Clouds | Published [S] | On the M4, by arithmetic alone [E] |
|---|---|---|
| Frostbite 2016, volumetric, Xbox One: half resolution, 16 samples, 3/5 of the screen covered, worst case | 1.60 ms at 1080p, 0.91 ms at 720p; planar reflection 0.20 ms [FROST p. 45] | 0.5 to 0.7 ms |
| Horizon 2015, PlayStation 4: one pixel in 16 per frame, the others carried over | about 20 ms before that, about 2 ms and 20 MB after [NUBIS15] | 0.9 to 1.3 ms |
| Horizon 2017, PlayStation 4, clouds on half of the screen: 54 to 96 steps, 5 towards the sun | 22, 8.1, 3.34 ms with better marching; 1.2 ms without what lies below the horizon or behind things [NUBIS17 p. 95-98] | 0.5 to 0.8 ms, whole sky 1.4 to 2.1 |
| Forbidden West 2022, PlayStation 5, up to 1920 x 1080, 96 to 180 steps | 2 to 3 ms at most [NUBIS22 p. 183-184] | 5 ms and more |
| Voxel clouds to fly through 2023, PlayStation 5, 960 x 540 | 4 ms; 2.1 ms with the nearest 200 m at a quarter of the pixels [NUBIS23 p. 172-174] | 5 ms and more |
| A thin sheet from a 2D texture, as in Horizon's high clouds [NUBIS15] | no cost published | 0.1 to 0.2 ms |

The last column scales by peak arithmetic: 1.31, 1.84 and 10.28 TFLOPS for the consoles, and for the M4 4.26 on paper or 2.9 measured
[M4]. Marching mostly reads 3D textures, so memory may decide instead. **These numbers can rule out, not promise.** They rule out the last two
kinds of volumetric clouds. Whether the first kind fits needs a spike.

## Where clouds have to enter

| Part | How others do it [S] | Here [C] |
|---|---|---|
| Sky light and reflections | Frostbite draws clouds into planar reflections and environment maps too [FROST p. 45] | The sky is a panorama that is the same on both sides of the sun, so it cannot hold clouds. They need a map of their own: 512 x 512 over the upper half, light and transmittance, 2 MB. The background, `sky_light.slang` (light by direction, blurred reflections) and `rt_sky.slang` read it |
| Shadow of the sun | A 2D texture of transmittance, projected onto the world [FROST p. 42]. Better for the air: front depth, mean extinction and largest optical depth per texel, "Beer shadow map" [HILL20S p. 38-40] | One read where sunlight is computed: lit pixels, fog and air, and hits of rays |
| Bounced light (GI) | The same shadow texture dims the sun that the GI sees [FROST p. 42] | Belongs to the GI's owner: one factor on sunlight at a hit, and moving shadows keep changing what the cache holds |
| Air in front of clouds | Mean depth of a cloud, weighted by transmittance, then one read of the air [FROST p. 43] | `air.slang` gives it for any distance; it ends its grid at 32 km |
| Air below clouds | Mean transmittance and light of the layer change the light in the air [FROST p. 43-45] | Later; without it a closed cover leaves blue haze below grey clouds |

**Rays read the sky on the GPU.** The copy over the CPU, for which every picture waited after a change of the sky, is gone: `rt_sky.slang`
writes the panorama that rays read, for 0.02 ms [M]. Clouds go into the same panorama and need nothing new in the rays. At 256 x 128 a
mirror shows them coarsely; 512 x 256 should cost below 0.1 ms [E]. The path tracer refuses such a sky, because it picks directions from a
table that is only made for texels from the CPU. Comparisons with it need such a copy, in tests only.

**A sky that keeps changing** costs 0.45 ms per picture instead of 2.07 when its tables follow in six parts [M, sun in motion, 1920 x 1080,
both modes]. Clouds drift slowly, so the same can be spread over more pictures.

**At rest must stay reachable.** Every long average in the engine starts over when the sky changes: outdoors in fast mode the noise is
0.65 of 255 four pictures after a move and 0.14 after 256 [M, rms, 480 x 270]. So clouds follow the time of the simulation, and stand still
when it is paused and in captures. This takes nothing away [C]: the simulation is stopped until someone presses Play, so the editor comes to
rest as before; and while it plays, `publish_live` makes a new scene for every tick, so a running world is never at rest today either.

## Goal, order and where it stops

At most 1.0 ms at 1920 x 1080 with 3/5 of the picture sky, 1.3 ms with only sky, in both modes. In the village by day radiance takes 14.8 to 15.3 ms [M],
which leaves 1.4 to 1.9 ms at 60 FPS.

1. **Spike of one layer of thick clouds:** shape, light inside, and rebuilding, nothing else. Two tiling 3D noises made at the start and a 2D map for
   cover and type [NUBIS15]; light scattered once and many times, see below; traced at a quarter of the resolution, rebuilt at
   half with the pictures before, then scaled up, which Epic's documentation describes as one of its modes [UE-VC].
   **It stops if tracing and rebuilding take more than 0.75 ms** with 3/5 of the picture sky.
2. **What serves any kind of cloud:** the map of the whole sky for sky light and reflections, the clouds in the rays' panorama, and the shadow. Lit
   pixels and hits of rays have to read the same shadow, or ground in the shade throws sunlight onto walls. That takes a texture
   and its projection in `RtSceneView`, decided with the numbers of the spike.
3. **A thin, high sheet**, if the spike stops: 8 km up, bent with the earth, tiling noise read at two scales that drift apart, sunlight with
   a pattern that peaks forwards. 0.15 ms in the pixels that show sky [E].

| Budget, all [E] | ms |
|---|---|
| Tracing, 24 steps per ray on average | 0.35 to 0.60 |
| Rebuilding and scaling up | 0.15 |
| Sky light and reflections that follow | 0.20 |
| Shadow in lit pixels and at hits | 0.05 |
| **Sum** | **0.75 to 1.00** |

Tracing is reckoned from our own sky: 256 x 512 rays of 48 steps in 0.56 ms [M] are 11 million steps per ms, with two reads of 2D tables each. A step in
a cloud reads 3D textures; it is taken to cost 2 to 3 times as much [E].

**Light scattered many times.** Two octaves of approximated scattering [FROST p. 41] are 2 to 7 times too dark in thick clouds, compared with photons
followed through uniform spheres that absorb nothing (Henyey-Greenstein 0.85, optical diameters 30 to 80, least on the lit side) [computed on the CPU, 60,000 photons each]. What fits them for the same cost: with the optical depth t towards the sun and T along the sun's whole
way through the cloud, p(0.846) exp(-t) + 3.67 p(0.275) T / (T + 18.8) max(1 - 1.417 t / (T + 18), 0), where p(g) is that pattern. It is within 20 %
(rms) for diameters from 2 to 80, except straight towards the sun, where thin clouds are up to 3.5 times brighter than it says. Sky light needs no dimming in a
cloud that absorbs nothing: in even light it sends out just that light.
Those spheres are even, clouds are not, and an uneven one sends back less. So t and T in the second part count 0.7 times since version ten: for
stratocumulus over the sea an uneven layer sends back as much as an even one of 0.7 times its depth [CAH94]. For heaps that is taken over, not proven [E].

**What decides [limits set before building]:** `cover` 0 is the picture without clouds to the byte; sunlight plus sky light on the ground is within
3 % of a very fine march; no steps from picture to picture while they drift, by the measure of `live_test.cpp`; no ghosts at roofs and trees
against the sky in a slow pan; flicker of a GI-lit wall no higher than without them.

## The spike: what it cost and how it looks (2026-12-23)

Shape, light inside, the air in front, and rebuilding, in a copy of the engine (1f37d22 with d20a8c7); nothing of it is on main. The code and
the pictures are kept on this Mac in `build/cloud_spike`, outside git. The clouds are in the background only: sky light, reflections, rays and the ground do not know them. Everything at 1920 x 1080, internal and output. One
ray per 4 x 4 pixels (480 x 270), four pictures fill 960 x 540, combined with the pictures before. Layer from 1.5 to 3.5 km, noises of 128^3
and 32^3, a map of 512 x 512, cover 0.45 unless stated; 12 MB in all [calculated]. "4+1" are density reads towards the sun and behind the
point.

**Measured: the whole picture, by which the budget is judged.** GPU ms more than without clouds, median of the differences of six ABAB pairs,
24 steps, 4+1:

| | 3/5 of the picture sky | only sky |
|---|---|---|
| Fast, camera stands, clouds drift | **+0.73** | **+0.80** |
| Fast, slow pan, 10 degrees per second | +0.51 | +0.64 |
| Radiance, camera stands, clouds drift | **+0.71** | not measured |

**Measured: tracing and rebuilding alone**, GPU ms, camera stands unless stated. The limit of the spike was 0.75 with 3/5 sky.

| | 3/5 sky | only sky |
|---|---|---|
| 24 steps, 4+1 | 0.54 (tracing 0.33, rebuilding 0.21) | 0.60 (0.38, 0.22) |
| the same in the pan | 0.54 | 0.60 |
| 16 steps, 3+1 | 0.47 | 0.51 |
| 32 steps, 5+1 | 0.61 | 0.69 |
| 24 steps, cover 0.3 / 0.8 | 0.47 / 0.50 | 0.49 / 0.56 |
| 24 steps, radiance mode | 0.52 | not measured |

Each picture waited for the one before. Memory traffic of the CPU: 0.9 GB/s, 2.3 at most.

**Estimated, not measured:** sky light, reflections and rays that follow, and the shadow, 0.25 ms more. With the +0.71 to +0.80 above that is
about 1 ms for a camera that stands.

**Why standing costs more than panning** [concluded from the code, not measured apart]: without clouds a view that stands takes the cheaper
way of a picture at rest; clouds that drift take that away from every pixel. The gap between both rows is 0.16 to 0.22 ms. *An idea, not
built:* when nothing but clouds moves, keep the way at rest for everything else and make only the sky's pixels anew. Then the long averages on
the ground would stay as well. It holds only as long as light and shadow of the clouds do not move on the ground, or are taken as slow
changes.

**How it looks**, in pictures of the running renderer. Differences are root mean squares of display values, of 255:

- **Good [by eye]:** white tops, soft grey undersides and depth towards the horizon, by day and with the sun 4 degrees up.
- **No ghosts at roofs and trees**, by eye and measured at the end of one pan: within 16 pixels of them the sky is 1.4 from the picture at rest,
  elsewhere in the same rows 2.3. Without clouds it is 0.8.
- **Beside Unreal's new project [by eye]:** about as much cloud and contrast. Ours are lumpier and more separate, theirs fray into thin
  veils. Detail that wears away more than the edges, and thinner clouds between the thick ones, would help more than more steps. Brightness
  cannot be compared there yet (exposure), nor how fast clouds fade far away (our air is hazier). No picture of Unreal has clouds
  with a low sun.
- **24 steps against 192 (with 24+1 reads):** by day 2.2 above 30 degrees, 4.6 to 7.4 between 5 and 30, 4.0 below; the mean is within 1.0.
  With a low sun up to 8.7, and 3.3 too bright on average between 5 and 10 degrees. With 16 steps 4.4 to 9.2, and grain that one sees,
  so 24 is the least that will do. The exposure was automatic and came out 0.01 to 0.04 stops apart.
- **Fault 1, new sky in a pan:** where the picture uncovers sky, clouds are made of dots until enough rays have come: 4.7 in the last
  60 columns, 2.2 to 2.5 elsewhere. It needs more rays there, or a smooth guess for longer.
- **Fault 2, a mistake of the spike:** after a cut the first ray still counts 18 % in the average at rest after 150 pictures, where 3 % would be
  even, so fine grain stays. To be counted from the cut.
- **Noise while drifting:** 1.4 from one picture to the next. It does not grow over three pictures, so it is noise, not motion. Nobody has
  judged it in motion yet.

**Of the limits above** only the ghosts are checked. Cover 0, light on the ground, steps while drifting and the GI's flicker need the clouds
in the engine.

## In the engine (2026-12-23)

`SkyLight.cloud_cover`, the share of the sky that they cover, 0 to 1, 0.16 by default, 0 is off (until 2026-12-24 `clouds`, a level: see "The setting is the share"; where this page says cover 0.4, it is that
level, now 0.16). `shaders/cloud_layer.slang` is the layer and the light in it, `clouds.slang` the sharp picture behind
the scene, `cloud_sky.slang` the whole sky in 512 x 256, which sky light, reflections, harmonics and the rays' sky read, so all of them see the same
clouds. `engine/render/src/clouds.h`, `prepare_sky` in `renderer.cpp`. The wind carries them 11 m/s; time is that of the simulation, so a pause and a
capture hold them still. While they drift, the tables of the sky follow in 64 parts without steps. The GI is not told of a change by drifting clouds.

What differs from the spike, all of it by eye beside Unreal's new project:

- **Edges fray.** Density rises with the square, and the fine noise, which repeats every 0.8 km, takes away up to 0.45 and also moves the coarse one. The
  last cured edges that looked drawn out from below, like a zoom blur. Four times as many steps did not change them [M]: the cause was the shape,
  whose edges stood upright, and not the marching.
- **Large and soft**, chosen from seven shapes beside Unreal's pictures: few large heaps of 30 per km where they are densest. Smaller, denser ones
  (45 per km, fine noise 0.65) looked torn.
- **Bright from below.** The ground under the clouds sends back 0.28 in their light and 0.40 in that of the sky. A choice: Unreal's layer has 0.40,
  read back from its editor, but ground under clouds lies partly in their shadow, which is not calculated here.
- **Lit as level ground is.** What the sky sends into a cloud is weighted as for level ground: a layer is as flat, and gets as little of the arc over a sunken
  sun. The plain mean of the sky, as it was at first, painted every cloud orange long after sunset.
- **No repeats in line.** The coarse noise repeats every 15.2 km instead of 4 and is turned against the axes; along an axis the repeats of the spike
  stood in a column.
- **Less cover far away**, where one looks through the layer at a slant and gaps would close.

**Their light beside Unreal's** [M, 2026-12-24, radiance, internal = output, linear pictures without lens effects, in stops against Unreal 5.8.4]. The first column is
with the plain mean of the sky, held to twice what level ground gets after sunset, and with the whole depth; the second is as it is now:

| | before | now |
|---|---|---|
| clouds overhead, sun at -8 and -6 degrees, 512 x 512 | +2.11, +2.01 | +1.39, +1.39 |
| level floor under them, mean of 8 places, 160 x 90 | +0.74, +0.59 | +0.64, +0.51 |

By day, with the whole light of the sky (`SkyLight.diffuse` 1) and Unreal at its own exposure: the post's shade in a new project is 0.07 stops darker than Unreal's, mean of nine places, standard deviation 0.16
([validation.md](../architecture/validation.md), "The new project by day beside Unreal"); a figure's shadow on Mossbell's path is 0.11 stops brighter, and
one on its grass 0.15. Rows for shadows by day that stood here compared with pictures in
which Unreal's light was cut, and are gone.

**Ours lie less evenly than Unreal's** [M, the visible sky's mean light at nine places 1.5 km apart, 512 x 512]: it varies by 8 % in ours and by 2 % in Unreal. That is most likely where the 0.16 stops from place to place come from.
Somebody who walks does not see it, 0.3 % per 100 m (median, at most 0.9); with the wind the shade changes by 2 % a minute (at most 6). To be done with the clouds' shape. At night the clear sky itself is 0.5 to 0.8 stops brighter than Unreal's at -8 degrees,
and clouds low over the glow are as bright as before. Not known: how much of a scene's difference is only that the clouds stand elsewhere. The light on a
level floor differs by 0.2 stops (standard deviation, 16 places) at cover 0.4.

**The setting is the share.** `cloud_cover` says how much of the sky the clouds cover as level ground sees it, weighted by the height above the horizon. The shape of the clouds is set by a level, which was the setting
itself until 2026-12-24 and was not even: it hardly did anything below 0.25 and nothing above 0.85, and 1 left a fifth of the sky open [computed from the layer's shape, 16,000 rays]. A
thin veil counts for what it hides, not as a whole cloud. In the engine 0.16, 0.35, 0.6, 0.85 and 1 hide 0.162, 0.374, 0.625, 0.861 and 0.998 of the sky [M, 16 places, `cloud_test.cpp`]:

| level, the former `SkyLight.clouds` | 0.1 | 0.2 | 0.25 | 0.3 | 0.4 | 0.5 | 0.6 | 0.7 | 0.8 | 0.9 | 1 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| `cloud_cover` | 0.00 | 0.02 | 0.03 | 0.06 | 0.16 | 0.32 | 0.53 | 0.70 | 0.78 | 0.80 | 0.80 |

`engine/scene/src/cloud_cover.cpp` has the table between both. The default is a pair of its own, so its pictures stay the same. Above a share of 0.80 the level goes on to 1.75 and fills the holes that the heaps leave, until
nothing of the sky is open. A scene file with `clouds` is read by the same table and written with `cloud_cover`. Shadows of the clouds on the ground (`DirectionalLight.cloud_shadow_strength`) cover the same share. The light in the
shade follows the share: 174 nits of clouds at 0.16 and 366 at 0.32 on Mossbell's path.

**How the pictures are averaged.** One ray per 4 x 4 pixels, half the size of the picture drawn, combined with what is known from before:

- The place of the sun is compared with that of the picture before. Up to 0.034 degrees, 2 in a second, count as the same light, up to one degree as
  a light that changes (short averages); more is another time of day, and everything starts anew. Before, clouds kept the light of the old one for a while: the
  sky was 20 of 255 too dark after a jump from 4 to 60 degrees, now 1.5 in the first picture [M, 480 x 270, fast].
- Clouds that only drift stay under a quarter of a texel per picture. Then what is known is taken as it is, and averaged twice as long.
  Before, it was held within what the nine rays around it saw; when all of them missed a wisp, it went out and came back. Now a block of
  8 x 8 pixels usually changes by 0.03 of 255 from one picture to the next, one in a thousand by 0.78, and none by more than 1.25 [M, 480 x 270, fast].
- At rest the picture arrives within 0.08 of 255 of the averaged one after 140 pictures, 0.03 without clouds (mean difference, 480 x 270, fast) [M]. Another weight for
  the first, blurred guess did not change that: the cause is open.
- **Softer at a lower resolution scale**, as their size follows the picture drawn: 0.32, 0.66 and 1.01 of 255 (rms) from the native average at scale 1, 2/3 and 1/2;
  0.17, 0.21 and 0.22 without clouds [M, 480 x 270 output, fast].

How much of the sky is cloud under a sun 60 degrees high, the mean of a picture towards the sun and one away from it, 1920 x 1080 [M, rough: a pixel counts
as cloud by its colour]:

| Above the horizon | 3 to 6 degrees | 8 to 14 | 18 to 26 | 32 to 44 |
|---|---|---|---|---|
| Unreal 5.8.4 | 0.51 | 0.45 | 0.36 | 0.35 |
| Aether | 0.42 | 0.29 | 0.35 | 0.33 |

So above 18 degrees both have about the same, and between 8 and 14 ours has fewer.

**What they cost** [M]: 1920 x 1080 internal and output, M4, medians of six pairs with and without clouds in turn, while clouds drift. The memory traffic of
the CPU was 1.9 GB/s, which does not slow the GPU. "Alone" waits for the GPU after each picture; otherwise pictures overlap there, as in a window.

| ms more than without clouds | GPU, alone (range) | GPU, view runs through | Time per picture |
|---|---|---|---|
| Radiance, village, camera stands | 0.38 (0.28 to 0.43) | 0.42 | 0.41 |
| Radiance, village, slow pan, 10 degrees per second | 0.42 (0.33 to 0.50) | 0.40 | 0.38 |
| Radiance, village, 3/5 of the picture sky | 0.54 (0.48 to 0.62) | 0.51 | 0.55 |
| Fast, village, camera stands | 0.47 (0.43 to 0.50) | | 0.41 |
| Fast, new project, only sky | 0.70 (0.66 to 0.71) | | 0.71 |

A run before, with 2.2 GB/s, said 0.57 to 0.81 per picture, and 1.55 on the GPU for the village at rest. Pictures alone do not show that value, so it was
waiting where pictures overlap, not work.

Missing: the clouds' shadow on the ground and on the hits of rays, which both have to read the same; the air below clouds; other kinds of clouds.

## Beside Unreal

- Our session of 2026-12-23 has two pictures with the template's own sky: many small, soft heaps over about half of it [estimated by eye]. None shows
  clouds with a low sun; the evening there has a clear sky.
- Clouds do not work with ray tracing features there and are considered only as rendered into the Sky Light [UE-VC].
- **The sun of the template level casts no cloud shadows:** its light has `cast_cloud_shadows` off, and its sky light has `cloud_ambient_occlusion`
  off, read back from the level in the editor (5.8.4, session of 2026-12-23) [M]. So a new project of ours without them does not lack what theirs has.
  The documentation describes the setting [UE-DL] and gives no default for it.

**What it is for:** beside Unreal's new project ours looks empty, because an even sky has no detail. A sheet gives detail and soft
light, but not the white heaps that Unreal shows. Only the thick layer does.

## Sources
- [FROST] Hillaire, Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite, SIGGRAPH 2016: https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/s2016_pbs_frostbite_sky_clouds.pdf
- [HILL20S] Hillaire, slides on sky and atmosphere, SIGGRAPH 2020: https://blog.selfshadow.com/publications/s2020-shading-course/hillaire/s2020_pbs_hillaire_slides.pdf
- [NUBIS15] Schneider, The Real-time Volumetric Cloudscapes of Horizon Zero Dawn, SIGGRAPH 2015: https://www.advances.realtimerendering.com/s2015/The%20Real-time%20Volumetric%20Cloudscapes%20of%20Horizon%20-%20Zero%20Dawn%20-%20ARTR.pdf
- [NUBIS17] Schneider and Vos, Nubis, SIGGRAPH 2017: https://advances.realtimerendering.com/s2017/Nubis%20-%20Authoring%20Realtime%20Volumetric%20Cloudscapes%20with%20the%20Decima%20Engine%20-%20Final%20.pdf
- [NUBIS22] Schneider, Nubis Evolved, SIGGRAPH 2022: https://advances.realtimerendering.com/s2022/SIGGRAPH2022-Advances-NubisEvolved-NoVideos.pdf
- [NUBIS23] Schneider, Nubis Cubed, SIGGRAPH 2023: https://advances.realtimerendering.com/s2023/Nubis%20Cubed%20(Advances%202023).pdf
- [M4] Peak 4.26 TFLOPS on paper and 2.9 measured (search extract, paper not opened): https://arxiv.org/pdf/2502.05317v2. Consoles (search extracts, no maker's page found): https://www.gamespot.com/gallery/console-gpu-power-compared-ranking-systems-by-flop/2900-1334/4/, https://psu.com/news/ps4-teraflops-vs-ps5-teraflops
- [CAH94] Cahalan, Bounded cascade clouds: albedo and effective thickness, Nonlinear Processes in Geophysics 1, 1994 (abstract and summary read, not the whole paper): https://npg.copernicus.org/articles/1/156/1994/
- [UE-VC] https://dev.epicgames.com/documentation/en-us/unreal-engine/volumetric-cloud-component-in-unreal-engine
- [UE-DL] https://dev.epicgames.com/documentation/en-us/unreal-engine/directional-lights-in-unreal-engine
- [UE-PY] https://dev.epicgames.com/documentation/en-us/unreal-engine/python-api/class/DirectionalLightComponent?application_version=5.6
