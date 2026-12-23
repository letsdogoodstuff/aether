# Clouds: costs, how they enter the light, and a first version

Nothing here is built. Decided on 2026-12-23: a spike of the thick layer comes first, beside the way to the Stage 3 gate and after its work
in the queue. Labels: [S] sourced, with the page of the source; [E] estimate; [M] measured on the M4; [C] read in our code. Only public talks,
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

**What decides [limits set before building]:** `cover` 0 is the picture without clouds to the byte; sunlight plus sky light on the ground is within
3 % of a very fine march; no steps from picture to picture while they drift, by the measure of `live_test.cpp`; no ghosts at roofs and trees
against the sky in a slow pan; flicker of a GI-lit wall no higher than without them.

## Beside Unreal

- Our session of 2026-12-23 has two pictures with the template's own sky: many small, soft heaps over about half of it [estimated by eye]. None shows
  clouds with a low sun; the evening there has a clear sky.
- Clouds do not work with ray tracing features there and are considered only as rendered into the Sky Light [UE-VC].
- **Does the sun of the template level cast cloud shadows?** The documentation does not say. It describes the setting, "Whether the light should cast
  any shadows from the clouds onto the atmosphere and other scene elements" [UE-DL], and gives no default for it, nor does the page of the
  component [UE-VC] or the Python reference [UE-PY]. Ours is decided when there are pictures with and without.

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
- [UE-VC] https://dev.epicgames.com/documentation/en-us/unreal-engine/volumetric-cloud-component-in-unreal-engine
- [UE-DL] https://dev.epicgames.com/documentation/en-us/unreal-engine/directional-lights-in-unreal-engine
- [UE-PY] https://dev.epicgames.com/documentation/en-us/unreal-engine/python-api/class/DirectionalLightComponent?application_version=5.6
