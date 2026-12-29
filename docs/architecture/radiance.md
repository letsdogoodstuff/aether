# Aether Radiance: design

Status: direction accepted by the lead on 2026-12-22, to be proved or rejected in Stage 3. Evidence, sources and cost
estimates are in `docs/research/lumen-report.md`; section numbers below refer to it. All budgets are estimates until
measured in the engine.

## Decisions

| # | Decision | Reason | Reversal trigger |
|---|---|---|---|
| R1 | Hashed world-space irradiance cache with real albedo and emissive at the hit, not mesh cards (2.3) | Hardware hits carry UVs. No capture pass, no import step, works on skinned meshes, keeps texture detail in reflections | Leak or mirror-shadow tests fail after tuning; then cards behind the same lookup |
| R2 | Octahedral screen probes, guided rays, filtering in probe space (2.6) | Best published indoor quality per ray | Over 8 ms in Stage 3; then the per-pixel SH gather |
| R3 | World radiance cache for distant light (2.7) | Stable small bright sources, short screen-probe rays | none expected |
| R4 | Dedicated reflection rays below roughness 0.4, probes above (2.10) | Published, large saving | Visible seam in the roughness ramp |
| R5 | Own denoising; MetalFX denoiser never the baseline (2.12) | 8.6-11.0 ms measured at 720p, and it is Apple only | Re-measured far cheaper in the engine |
| R6 | No distance fields on desktop (2.2) | Memory and update cost; hardware rays suffice | Overlap stress scene fails after proxy merging |
| R7 | Irradiance-field Lite path sharing the world cache | Candidate for bounce light in `fast` mode, and a fallback | Too slow for `fast`; then sky plus AO only |

R1 is the largest departure from Lumen. Epic still ships cards with hardware rays, so the risk is real. The lookup stays
behind one function: `irradiance(position, normal, instance)`.

## Frame

```
TLAS update -> HZB -> irradiance cache update -> world cache update
   -> probe placement and guiding -> probe rays (screen, then hardware)
   -> probe filter and SH -> integrate -> short-range AO (open, see below) -> temporal
   -> reflections -> composite -> upscale
```
Measured ray rates (`docs/research/metal-rt-spike.md`, re-run by the lead, 294 cases within a median ratio of 1.002) put
the planned rays at about 1.0 ms indoors and 2.0-2.6 ms in foliage, against 2.4 ms assumed in the estimate. This is
arithmetic from isolated tracing, without cache lookups or contention, so the budget below is kept unchanged. Consequences:
alpha-tested rays must use Metal's `intersector` (the query API took up to 5.5x as long), rays need no sorting pass, and
probes save time through fewer rays, not faster ones.

Budget at 1280x720 internal: about 8.4 ms (5.9-11.7), plus about 1.8 ms to upscale to 1080p, leaving about 6.5 ms for
everything else. Each pass has a fixed work budget and its own GPU timer.

## State in the renderer (2026-12-22)

`engine/render` has it as render mode `radiance`: diffuse GI and, since 2026-12-23, reflections (see below). One `RtScene` serves GI and, in both modes, ray-traced
shadows. GI replaces sky ambient and ambient occlusion. **Open:** the short-range term per pixel of the frame above does not exist yet
(its placeholder, a pass that changed nothing for 0.39 ms at 1920x1080, went on 2026-12-24). Light that changes within less than the distance of two probes, such as
in corners, is lost until then. Adding the occlusion of `fast` instead would darken twice (measured against Cycles at 640x360, places with an occluder within
0.4 m, window_room / cornell / emissive_room: now +4 / +1 / -2 %; with a radius of 0.1 m +2 / 0 / -5 %, of 1 m -36 / -25 /
-37 %). Meshes are the built-in shapes, without textures.

`tests/render/benchmarks.py` builds the scenes by command and also writes them as benchmark files with the same shapes.
Measured against Cycles (1024 spp, 640x360, Principled material, which like ours takes the reflected share out of the
diffuse layer), 64 frames averaged after 64 for the light to spread: mean luminance cornell -0.8 %, window_room -1.0 %,
emissive_room -0.5 %. Regions are within 7 %, but for the floor beside the cyan strip (-8 %, blue -23 %), where the strip's
own reflection is missing. The additive material of `benchmarks/` is 2 to 5 % brighter. Against the matte reference of
`benchmarks/out/reference/cornell_main.exr` (35,840 spp) cornell is +2.8 %, as our materials always reflect 4 %. In motion
the walls of emissive_room show faint blotches.

GPU time of a frame on the M4, native, no upscaling, ms:

| | 1280x720 fast | radiance | 1920x1080 fast | radiance |
|---|---|---|---|---|
| cornell | 1.53 | 3.51 | 3.13 | 6.76 |
| window_room | 2.61 | 4.53 | 6.12 | 8.85 |
| emissive_room | 1.23 | 3.88 | 2.50 | 7.76 |

These scenes draw about 17,000 triangles at most. They say nothing about the Stage 3 gate, which has a million.

## Reflections in the renderer (2026-12-23)

`engine/render/src/reflected.h` owns them. In radiance mode each frame records `RealtimeGi`, then `Reflections`, both at the size
drawn, and the light is added once: by `resolve.slang` where it puts the frame together, or, where something reads that light as an image (water
and glass, particles, a capture of `indirect`, reflections off), by `bounced.slang` in a pass before:

    indirect = diffuse * gathered * occlusion + reflectance * reflections * (what the material's cavities leave of the lobe)

- `reflections` holds emissive surfaces, the sky without the sun's disk, and what surfaces send on. The highlights of lights are not
  in it; the direct pass adds them. With reflections on, neither the sky map nor the GI's mean light stands in for reflected light.
- `render.settings` has `reflections` (default true) and `fewer_rays` (default false); captures and videos record both. Without
  reflections the picture and the memory are as before: below roughness 0.3 a surface reflects only the sky, also indoors, and
  above 0.6 the mean light around it. Fast mode knows neither.
- If they cannot be made, for lack of memory or a shader, the capture or the window reports an error that names the setting. Nothing
  falls back silently.
- Haze and height fog are missing between a mirror and what it shows. Normal maps turn the mirror itself, but not surfaces seen in it.
- **Reflections show all of the sky**, also where it counts less for matte surfaces (`SkyLight.diffuse` below 1).
  Smooth ones trace rays. Rough ones, partly at roughness 0.4 and wholly from 0.5 on, read the GI's probes, which hold the lesser light. So
  `refl_blur` adds what is missing, by the share of the sky in each texel of a probe. That share is in the lowest 3 bits of the texel's hit
  distance whenever the factor is not 1; the distance is off by up to 1 % then. Light with a factor of 0.75 over that with 1, metal of
  roughness 0.5 and 0.8, before and now (320x192, measured, `light_test.cpp`): under open sky 0.749 and 0.999, in a dark room with a window
  0.750 and 1.001 to 1.002, on the ground under a sky that is ten times as bright below the horizon 0.750 and 1.010 to 1.013.
- Cost, measured on the Mac mini M4 in the live window at 1920x1080 internal and output, camera turning, by turns with the setting
  off (medians of 3 to 4 rounds, release):

  | scene | without | with | `fewer_rays` | reflections cost |
  |---|---|---|---|---|
  | village by day | 14.1 ms, 69 FPS | 17.1 ms, 57 FPS | no gain | 3.0 ms |
  | glossy_room | 10.2 ms, 86 FPS | 18.7 ms, 52 FPS | 17.5 ms, 56 FPS | 8.5 ms |

  Memory: 186 MB more at 1920x1080 (557 instead of 372 MB in the category `radiance`, by tests/render/reflection_test.cpp).

## Reflections: how the rays of a pixel are added up (2026-12-23)

A glossy pixel shares the rays of up to 8 neighbours. Rays follow the lobe, or are aimed at emissive triangles. The light is a
weighted mean of what the lobe's rays found, plus the light of aimed rays over the number of all rays. Three rules in
`refl_trace.slang`, `refl_gather.slang` and `refl_filter.slang` keep it right:

- **Small lamps are counted, by all rays alike.** Aimed rays and the lobe's rays share the light of an emissive triangle, and the
  shares only fit if both sides are divided by the number of rays. That holds for triangles that the lobe's rays find with less than
  90 % of all finds (`kOwnFinds`). Light that fills the lobe has less noise in the weighted mean.
- **Each ray knows how often the lobe was followed.** Where other rays are aimed, the lobe is followed less often, by a share that
  differs from pixel to pixel. Without it, light that aimed rays leave to the lobe counted too little.
- **The filter goes by the larger noise of two pixels**, so that both take from each other alike. By its own noise alone, a bright
  pixel took in dark neighbours that did not take it, and light was lost.

Light found / exact on a metal plate, against the path tracer (320x192, release, M4, three runs with other random numbers; the
standard error is at most 0.02, at 0.42 at most 0.003):

| | before | now | noise before | now |
|---|---|---|---|---|
| 1 lamp of 12 cm, roughness 0.12 | 1.054 | 0.988 | 5.4 % | 5.5 % |
| 0.2 | 0.974 | 1.004 | 5.3 % | 5.0 % |
| 0.3 | 0.971 | 1.000 | 4.8 % | 4.6 % |
| 0.42 | 0.970 | 0.999 | 4.5 % | 4.3 % |
| 8 lamps, roughness 0.12 | 1.014 | **1.056** | 11.1 % | 9.5 % |
| 0.15 | 1.018 | **1.055** | 12.5 % | 10.8 % |
| 0.2 | 0.992 | 1.025 | 13.7 % | 11.1 % |
| 0.3 | 0.951 | 1.016 | 13.0 % | 9.8 % |
| 0.42 | 0.906 | 0.985 | 10.7 % | 8.4 % |
| panel about as wide as the lobe, 0.15 | 0.994 | 1.014 | 3.2 % | 3.3 % |
| 0.3 | 0.997 | 1.010 | 4.2 % | 3.7 % |
| large panel close by, 0.15 | 0.973 | 0.976 | 1.5 % | 1.5 % |
| 0.3 | 0.975 | 0.995 | 2.2 % | 2.2 % |
| 0.42 | 0.970 | 0.999 | 3.2 % | 3.0 % |

What it costs in `glossy_room` (1920x1080): in motion 2.8 % more specks, 1192 +- 4 instead of 1160 +- 10 in four starts, while the
strongest get weaker (99.9th percentile of the grain 91.0 instead of 92.2 %); the glossy floor at rest is off by 6.5 instead of 6.1 %
in blocks (one start). `compare.py specks` counts them; its help has the calls.

**Tried and left out:** dividing all light by the number of rays, where each ray only says how far it is off a guess, the mean c of
the other rays: c + sum of w * (L - c) / N. The floor at rest came to 5.0 %, but in motion the lamp's image in metal balls broke up
into dots on that floor: 1281 +- 1 specks, 99.9th percentile 109 %. Two stricter guesses did not cure it (1248 and 1274).

## Reflections: rough surfaces in quads (2026-12-23)

Rough surfaces that are no metals reflect about 4 % of the light, and that evenly. `refl_classify` finds the tiles of 8x8 pixels that
hold nothing else, besides sky: soft tiles. There `refl_soft` looks up the screen probes for one pixel of 2x2, by turns, and keeps one
average over frames for the four (`soft`, a texel for 2x2 pixels). A second estimate uses part of the otherwise idle `history`
texture, as described below. All other tiles go through `refl_rough` or rays. When a tile changes its kind, rough surfaces
carry their estimates across the boundary.

GPU time of all reflection passes, release, M4, radiance, 1920x1080 internal and output, at rest, medians of three pairs by turns, measured on
3638e9d. The CPU moved 1.2 GB/s in the median, 21 GB/s for a moment; the pairs of a scene differ by 0.02 ms at most:

| scene | before | in quads |
|---|---|---|
| village by day | 2.67 ms | 2.25 ms |
| village at night | 2.67 ms | 2.25 ms |
| stage3, a room with sun and a lamp | 3.74 ms | 3.21 ms |

Against the path tracer (village at night at rest, 2048 samples, linear light, 8x8 pixels, mean of six starts, measured on 62127a5):

| relative error | before | in quads |
|---|---|---|
| all surfaces | 6.16 % | 6.03 % |
| the 5 % of places where both differ most | 25.9 % | 24.6 % |

`change_test.cpp` holds what may not get slower: 90 % of a lamp's light within 8 frames of its switch, also on rough floors.

## Rough wood near small bright lights

A screen probe can feed sixteen quads. A single bright observation would sometimes pass
the old agreement test as a change of lighting across the tile. Throwing away the older
samples at that moment gave the bright ray most of the weight. The effect stood out
while lights far from the camera were moving or switching on and off.

* `RealtimeGi::light_change()` exposes the existing comparison of the same probe rays before and
  after a lighting edit. It returns an empty handle while the change map is idle. The reflection
  pass uses that evidence at the receiving surface to shorten its average after a switch.
  A ray that helped detect the switch can itself be unusually bright. Give the extra
  weight to the following independent sample. Glossy dielectrics retain their estimate
  of the noise when only a distant light changed.
* On rough dielectrics, a second, faster mean passes an observation to the display over
  several frames. The two means together have the former mean age once settled. While an
  object moves, the slow estimate can catch up to a persistent change in the fast one.
  Only the **previous** estimates and deviation determine this extra weight.
* On a soft tile the first 4×4 of the 8×8 per-pixel history is otherwise unused. It holds
  the fast RGB and a deviation for each quad. Mixed tiles reuse their luminance trend.
  Transfer the two estimates with the surface, recovering the actual representative at an
  edge or beside sky. Reject incompatible finishes and keep the ray path out of those
  shared slots even when detail changes live. No new render target or dispatch.
* On a newly visible grazing edge, irradiance divided by π gives a broad estimate in nits.
  Use it during the first two rough observations, reducing the influence of a borrowed
  probe. The directional samples take over immediately after that. Skip camera cuts and
  views with history disabled.

The regression in [change_test.cpp](../../tests/radiance/reflections/change_test.cpp)
looks at eighteen 16×16 areas on a varnished floor at 192×112, with a 900 nit panel and
reflection detail 0.46. It allows 64 frames to settle, then watches 96 frames at rest and
96 with a point light switching outside the room, beyond its range. It also switches a
lamp **in** the room, turns the panel off and back on, and tests the disappearance and
return of an occluder in another scene.
[energy_test.cpp](../../tests/radiance/reflections/energy_test.cpp) changes reflection detail
on a 127×73 viewport and tests the shortest histories.

On Apple M4 with Metal validation, the same chamber and the same probes gave these
results with the earlier and revised reflection shaders. Absolute numbers vary a little
between runs. The tests constrain the relative jumps, mean energy and response time.

| Floor measurement | Earlier | Revised |
| --- | ---: | ---: |
| Largest jump at rest, nits | 0.234 | 0.063 |
| Largest jump with the distant light switching, nits | 4.700 | 0.088 |
| Mean with the distant light switching, nits | 5.423 | 5.432 |
| Extra light present 8 frames after the local lamp went on | 96.7% | 102.1% |
| Extra light left 8 frames after the local lamp went off | 4.2% | 3.5% |
| Frames to remove 90% of the dark reflection on wood | 10 | 7 |
| Frames to restore 90% of that reflection | 12 | 13 |

A slower prototype took 27 and 30 frames for the last two checks. The limit is now 20
in both directions on wood. The separate lamp test still allows at most 8 frames.

### A switched light reflected on brushed metal

The same problem could still reach metal when all the reflected light came from
screen probes. These pixels get three times the samples, but several samples can
refer to the same bright probe. The extra directions did not protect them from
a reset when a distant lamp changed. Use the same two averages as the other
probe-only pixels. The fast estimate fits in the luminance trend. Keep the surface's
own colour, and reserve the irradiance estimate for non-metal edges. Mirrors and
metals with a traced ray keep the image reprojection path.

The same 18 patches in the room above now also cover a surface at 0.44 roughness
and 0.68 metallic. On the M4 the largest jump with the remote lamp switching was
1.451 nits before and 0.062 after. The mean was 5.758 and 5.753 nits respectively.
Eight frames after a local switch, the measured response rose from 88.2% to
102.9% of the added light. When the lamp went out, the remainder fell from 15.8% to
2.7%. The regression limits the largest jump on both finishes to 8% of the mean.

A second metal at 0.32 roughness mixes probes with traced rays. Keep the same
reprojection and change detection, but use the local lighting evidence before
treating an edit as a switch. Metals lit entirely by rays, and mirrors, still follow
a switch immediately. The largest jump on the mixed surface came down from
1.19 to 0.39 nits. Its 12% limit allows for the extra variation of traced rays.

## Reflections: a mirror that finds no light yet (2026-12-24)

Rays whose hit no lit cell knows do not count. A mirror has no others, and stayed black where a ball touches the floor: 1,754 to 2,566 of
50,000 pixels in the first picture after a cut, up to 24 in the fifth, up to 3 in the 65th (1920x1080, eight cases, measured). Now:

- **No light from a cell that is still new is not known light.** Below 4 updates (`gi_updates`), its remembered rays are not complete.
- **A pixel that has nothing at all takes a guess**: the rays of the 8 pixels around it, else the screen probes in the mirrored directions, else
  the mean of the nearest probe, else of those 16 to 128 pixels away. It counts little (confidence 0.05), so that the first known light
  replaces it.

No pixel is black in pictures 5 and 65 any more; in the first 0.40 % are, in the mean of seven runs with eight cases each, and 1.92 % in
the worst case. The goal was 1.5 % for every case; 3 of the 56 miss it. How many are left is chance: the same ball had 36 in one run and 926 in
the next. In some of these pixels a ray says black, for others no guess is found. A dark room that a mirror shows beside a bright panel is too
bright in the first picture after a cut only (`image_test.cpp`).

GPU time of the frame, 1920x1080, `radiance`, release, M4, before the last addition (probes farther away, places in the shadow):
+0.02 ms in the village by day, +0.01 at night, −0.06 with the lamps off, and +0.03 in a dark hall with one torch, where the reflection
passes alone take 0.054 ms more.

## Reflections: known limits (2026-12-23)

An independent review and its CPU models found these limits, and a test the last one. They are not fixed:

- **Small, very bright emissive surfaces.** The density of an aimed ray is stored as a half float of at most 60,000 per
  steradian, and radiance is cut at 60,000 nits. By the model, at roughness 0.2, a 3 mm LED of 50,000 nits comes out 2.5 times
  as bright as it should, one of 1,000,000 nits 0.4 times, a 5 cm bulb of 100,000 nits 0.6 times. RtLights are not affected
  where rays sample them. Way out: store the square root of the density, and radiance times the exposure.
- **3840x2160 internal.** Indirect dispatches there reach 129,600 groups in one dimension. D3D12 allows 65,535; Metal took
  such dispatches so far. 2560x1440 fits, with 57,600. Way out: spread the groups over two dimensions.
- **Several small lamps in a narrow lobe** come out too bright: 8 lamps at roughness 0.12 and 0.15 by 5 to 6 % (table above), one lamp
  by nothing. The cause is not proven.
- **Pixels that can use a single ray,** as on very thin things and with `resolve` off, are up to 20 % too dark near lamps, by the
  model: if that ray was aimed at the lamp, all other light counts as none.
- **Wide lobes show highlights only on average.** Where a ray's bundle is wider than a cell of the irradiance cache, light of
  RtLights on what it hits comes from the cell, which does not know from where it came.
- **The GI takes metals for matte surfaces of their color.** What a mirror throws on as a beam is spread around it instead. In a test, a room
  lit through a doorway shows 29 % of the light that the path tracer finds in it. With a matte plate in place of the mirror opposite, the
  path tracer itself finds 38 %: so the missing beam is most of the gap, and the step from 38 to 29 % is not explained (320x192, measured,
  `image_test.cpp`). This is a matter of the GI, not of the reflections, which show what it knows.
  In the open it is small. The starter's gold post in the sun, clear sky, nits in the path tracer / the path tracer with a matte post of the same color / ours with the gold post: sunlit floor in front 3946 / 3676 / 3675,
  shaded floor between ball and post 432 / 503 / 532 (tracer 640x360, 4096 samples; ours Radiance, 1920x1080 internal and output; measured). So metal is not counted twice: its light goes the wrong way.

## How the light gets into the cache, and out of it again

- **Emitters are sampled directly.** Every cell that is lit in a frame sends one shadow ray to a triangle of the scene's list of
  emissive triangles. Its bounce rays can hit the same triangles, so both are weighted by the balance heuristic and
  nothing counts twice. A link to a cell stores the material it hit and the share that counted, not the light itself: a lamp whose
  material is dimmed reaches all cells that see it with their next update.
- **Small lamps in the image.** A lamp's globe of 40 cm fills a hundredth of a map texel at 5 m, so a probe's 64 rays find it once in
  dozens of frames. Two more rays per probe go straight to emitters: of 16 points drawn from that list, two are kept by the light they
  would give. Rays that find an emitter by chance count for the rest, so nothing counts twice, and near large panels only those count.
  Only probes to which it matters send them: where glowing meshes give the cell below the probe at least 0.25 % of its light, where that
  cell does not know yet, and everywhere just after a switch. The share is each cell's own, so a dim room beside a bright one keeps them.
  A cell knows after 32 updates, when its count is full.
  Neighbouring probes share these rays. The light comes from the neighbours' rays, but whether it arrives, a probe asks its own
  where they went to nearly the same place; so shadows behind thin posts stay. A ray that a lamp's own near side stops says nothing.
  **Who gets the rays.** A glowing mesh is picked by the square root of its power (area times mean luminance), a triangle in it by its area.
  By power itself, one strong thing takes the rays from all others wherever it stands: in a dungeon, a daylight panel behind a door had 99 %
  of the power, and the red light of a skeleton's eyes lay on the carpet in clouds. The root gives it 72 %. What a point brings is divided
  by its chance either way, so the mean does not depend on the choice, only the noise. The second cause of the clouds were cells that said
  after 8 updates that nothing glows here, when they had not met the eyes yet. Measured 2026-12-24 in that hall (1280x720 internal and output,
  radiance, 16 pictures after 64; blocks of 16 pixels and pixel noise of the bounce light, in red, against the path tracer with 4096 samples):

  | rule | blocks, 2 % to 98 % | pixel noise, median | worst twentieth |
  |---|---|---|---|
  | by power, a cell knows after 8 updates | 0.71 to 1.38 | 0.085 | 0.331 |
  | by the root, 8 updates | 0.78 to 1.17 | 0.058 | 0.258 |
  | by the root, 32 updates | 0.84 to 1.14 | 0.041 | 0.203 |
  | by the root, every probe aims | 0.83 to 1.13 | 0.041 | 0.201 |

  After 600 pictures instead of 64: blocks 0.84 to 1.18, noise 0.043 and 0.204; by power 0.77 to 1.22, 0.070 and 0.271. Rays that go half
  by power and half by the root were no better. A room with one strong lamp and 60 faint ones does not get noisier (blocks vary by 1.42 % over
  time either way), nor does `emissive_room` with its panel (pixel noise 0.006 in the median, 0.071 and 0.070 in the worst twentieth).
  Not measured: more than 60 weak lamps beside a strong one, whose share falls with the root of their number (calculated: 500 lamps of a
  thousandth of its power each leave it 6 % of the picks, by power 67 %); and the cost where a cell's count never gets full, beside a torch that
  flickers or a glow that moves. The probes there always aim. In a fight that stood still the cure cost 0.07 ms at 1920x1080.
  Known limits, measured: with a lamp behind a wall that is 30 or 300 times as strong as those in the room, blocks vary by 3.7 and
  6.6 % instead of 3 %, since most aimed rays go to that lamp; the mean stays right. By power it was 4.7 and 6.1 %, so the root is a little
  worse at 300 times (means of four starts). The cure is a cell that learns which lamps it
  cannot see. Next to large glowing walls the mean is up to 4 % too dark at 0.5 m and up to 2 % too bright at 1.25 m.
  The light of a small glowing thing that is carried at 1.2 m/s is 36 cm behind it, 18 pictures (measured 2026-12-24, a ball of 10 cm in a
  room of 6 x 5 m, mean of five starts; 47 cm and 23 pictures before `RtChange::glow_moved`). While it moves, its light is 8 % brighter
  than at rest, 9 % before; the cause is not known. A carried torch is a lamp as well: its direct light does not trail, only what
  bounces does. So this shows with glowing objects that have no lamp.
  The light of a skeleton's eyes itself, in red, taken as the picture with it less one with black eyes (the dungeon hall, standing still, 1280x720
  internal and output, radiance, five stretches of 16 pictures, path tracer with 4096 samples), as a share of the path tracer's:

  | | all | weakly lit half | middle | brightest tenth, close to the eyes |
  |---|---|---|---|---|
  | by power, a cell knows after 8 updates | 1.016 ± 0.021 | 0.978 ± 0.015 | 0.934 ± 0.005 | 1.057 ± 0.032 |
  | by the root, 32 updates | 1.032 ± 0.017 | 1.001 ± 0.015 | 0.960 ± 0.008 | 1.066 ± 0.030 |

  ± is the standard error over the stretches. The middle is closer to the path tracer by more than the scatter; the other differences are
  within it, that of the sum too. If the sum did rise, it is because light was missing away from the eyes, which had hidden part of what is too much
  close to them. That excess of about 6 % was there before, and its cause is not known.
  An earlier comparison in the vault, 41 % too bright in green, was wrong in its measure: the eyes of the other picture still glowed there
  without giving light, and the path tracer's rough surfaces mirrored them. The vault has not been measured again.
  All light together was 4 to 13 % below the path tracer in the vault, with a fight standing still (1080p native, four starts). Almost all of
  that are flames with `emissive_lights` off, which the path tracer mirrors on rough surfaces and we do not. A torch's flame is as bright
  as its lamp (measured beside one: 0.92 to 0.96 of the lamp's highlight), so there the path tracer counts the same light twice. The
  candles' flames are about 25 times brighter than their lamp (estimate from the scene's sizes), so there it is mostly light of its own.
  The scatter within a second fell to 0.32 on the floor and 0.43 in the worst 5 % of the picture; on the right wall it is 0.40, and the
  limit set for it was 0.33.
- **Who keeps a cell alive.** Only rays that matter to the image do: those of probes, of pixels without a probe, and of passes that
  read through `gi_lookup`. Rays of cells pass on the time stamp of the cell they come from. If each cell kept others alive by
  itself, cells that light each other would stay forever and fill the table.
- **Close to other surfaces** light changes within a short way, and a probe says little about a place that is far from it by that
  measure. Every probe notes the harmonic mean distance of what its rays meet, weighted by the cosine (Ward, Rubinstein and Clear 1988).
  Two probes share their maps in full while they stand closer than a quarter of it (of the smaller of the two), and not at all from
  half of it on. At a pixel the nearest probes count most, by the mean of all probes around it. One measure for all of them matters: if
  each probe weighs itself by its own, those beside a wall count less than those far from it, and their light is lost (measured).
- **Same surface.** Probes are read, filtered and compared only where they lie on the surface in question. That screen probes are weighed by plane
  and normal is an idea of Wright's talk ("Radiance Caching for Real-Time Global Illumination", SIGGRAPH 2021); curves and widths are ours.
  Two curves do it everywhere, in GI and reflections: `fade(d, w)` = (1 - (d/w)^2)^2 for the distance from the plane (Tukey's biweight), which is
  0 from the width on and has no kink, and `facing_alike(cos, least)` = the square of how far the cosine is from `least` to 1.
  - Water parts them as well. A probe notes at which height the eye looks through the surface of level water at it: one ray to the eye for each probe,
    and none in scenes without water. Pixels, other probes and reflections on the other side of that height do not take its light, and such a pixel
    does not read a cell whose sample point lies below. Numbers: "The foot of a rock in a pool" in `validation.md`.
  - `kSamePlane`, 7.5 mm for every metre from the eye: where light is read. `kSharedPlane`, 10 cm per metre: where probes only share what
    their rays met, or choose rays. `kChangePlane`, 5.5 cm: where neighbours agree that light has changed. Reflections use 2 cm where rays are
    gathered and 1 cm in the filter. The last three were not swept; they put the half value where it was before.
  - Measured 2026-12-24 (1280x720 internal and output, mean of 200 pictures at rest, path tracer with 512 samples; blocks of 4 pixels: median
    of the relative error in all blocks, what the worst twentieth of the blocks at edges exceeds, and how many probes beside the grid each asks for):

  | width | `furniture_room` | `window_room` | `emissive_room` | probes beside the grid |
  |---|---|---|---|---|
  | before (another curve) | 0.033, 0.334 | 0.032, 0.243 | 0.018, 0.684 | 562, 362, 199 |
  | plane 4 mm | 0.033, 0.336 | 0.032, 0.240 | 0.018, 0.654 | 677, 382, 242 |
  | **plane 7.5 mm, shared 10 cm** | 0.034, 0.336 | 0.032, 0.239 | 0.018, 0.679 | 555, 362, 199 |
  | plane 15 mm | 0.034, 0.339 | 0.032, 0.240 | 0.018, 0.704 | 444, 342, 172 |
  | plane 30 mm | 0.034, 0.338 | 0.032, 0.243 | 0.018, 0.706 | 381, 335, 158 |
  | shared 5 cm | 0.033, 0.334 | 0.032, 0.240 | 0.018, 0.679 | |
  | shared 20 cm | 0.034, 0.335 | 0.032, 0.237 | 0.018, 0.679 | |

    So the width hardly matters for most blocks: two runs of the same setting differ as much. Only beside the panel of `emissive_room` edges get worse
    with a wider plane. A narrower one asks for up to a fifth more probes. 7.5 mm costs what it did before. Only standing pictures were compared.
- **Pixels without a probe** read the cell at their own place. That happens at small things and where the 900 additional probes
  are used up. Such a pixel is as coarse as the cell, but not dark, as long as the table has room for the cell.
- **After a change of light** the image must forget what it averaged. `RtFrame` announces changes of lights, the sky and materials.
  For 24 frames from then on, probes tell where it matters. A cell remembers what it held when it lost its weight after the switch,
  a material what it emitted, and the sky is kept in the 64 directions of a probe's map, so every ray of a probe tells how much
  light the same place gave before. Where neighbours on the same surface agree that this makes a difference of more than 4 %, the
  image's average gets shorter, down to 4 frames from 15 % on.
  Tracing, resolving and gathering have programs of their own for these 24 frames (`trace_switched`, `resolve_switched`,
  `integrate_switched`), so that all other frames do not pay for it. All are compiled when the mode starts, not at the first switch.
  Comparing the probes' light with what the image remembers needs no memory, but the two come from different rays: at night their
  noise passes for a change, and every switch of any lamp made the whole picture restless (measured, see the backlog). Each pixel
  deciding for itself would be faster to write, but the change would then run over the walls in patches.
- **When cells forget.** Which cells start over must not depend on the light they see. Rays that happened to find much light look
  like a change more often than rays that found little, so choosing by them adds light: 5 to 20 % in a room behind a doorway. So
  after a switch every cell loses weight once, whatever it sees, and keeps its value, since its rays are still true. At rest an
  average loses weight only if its links changed by more than they differ among each other, and keeps its value as well.
- **Geometry that moved** makes remembered rays wrong: they go through a door that is closed now. While something moves, nothing is
  lost, because short averages would make the light restless for as long. A cell that was near counts how often it is lit after the
  last movement, and when all its 16 remembered rays are newer it starts over from them. Near means that what moved can fill 0.5 % of
  the cell's directions, weighted by the cosine: a box of 1 m counts up to 10 m away. One box covers a whole movement, so that its
  end reaches every cell that was near on the way; there are 16, and what finds no room joins the one that grows least by it.
  A surface that turns solid or clear is such a change too, glowing or not, once its opacity has changed by a tenth. If it keeps
  wavering, it falls silent after two seconds as well.
  Something that moves for more than two seconds without a rest falls silent, and is heard once more where it comes to rest. Movement
  below 1 mm does not count, since animation and physics change the last bit of things at rest, but it adds up. What turns in place
  without changing its box is not noticed after its first frame. The image does not look for changes after a movement: at night it
  would take noise for one.
- **Light that never rests** opens these 24 frames at its first change, and once more when it has been at rest for 8 frames, since
  the image is behind then. In between the image keeps its long average and stays calm. This is counted for each light by itself, the
  sun, the sky and glowing materials included, and `RtFrame` says by how much a light changed: a lamp that is switched while another
  one flickers, or one that flickered and goes out for good, opens the 24 frames as well.
  Flames that waver in steps or in gusts pause for longer than 8 frames and would count as switched each time. So a light that has
  stirred again after more than two rests is known for its pauses: from then on only a change of more than half its strength, or of more
  than twice its usual one and a fifth, is a switch, until it has been quiet for 10 s. The price: a lamp that is dimmed by less than half
  for the third time within 10 s is followed by the long average alone.
  It holds for lamps and for glowing meshes. Of a mesh `RtFrame` tells by how much the light changed that it sends out, emission times
  opacity, and it does not matter that the engine gives an edited material another number. A change of colour or roughness alone is none.
- **Reflections listen to switched panels too** (2026-12-24). For 16 frames after a lamp's change their averages notice smaller differences. A
  glowing mesh now does the same if what it sends out changes by more than 2 % after 8 frames of rest, or by more than half at any time. One that
  flickers is left to the averages: listening to every change of 0.1 % made reflections up to 1.3 times as noisy. Frames until 90 % of the light is right
  on a metal floor, one of two panels switched, off / on (320x192, means of three starts, measured):

  | roughness | glow, before | now | comes and goes, before | now |
  |---|---|---|---|---|
  | 0 | 19 / 27 | 9 / 11 | 16 / 22 | 9 / 8 |
  | 0.3 | 20 / 25 | 10 / 12 | 19 / 17 | 11 / 9 |
  | 0.7 | 44 / 34 | 29 / 15 | 42 / 26 | 30 / 9 |

  Open: at roughness 0.7 a panel that goes out takes 29 to 31 frames. The light arrives within 6; pixels to which the panel gave little take the change
  for noise and average it over 32 frames. Shorter averages for all of them after a switch did not cure it (18 to 42 frames) and slowed roughness 0.3.
- **How calm is measured** (since 2026-12-23). Of every block of 16x16 pixels of a picture of 1280x720 that receives light, that is more
  than 1/1000 of the brightest block's: standard deviation over 200 frames without a change, divided by the mean; then the mean over
  these blocks. Bounced light only. The goal is 2 %, from the table and at eye level. Before, every block with any light at all counted,
  over 40 frames. That gives other numbers for the same picture: nearly black blocks vary by any amount and lift the figure, and in 40
  frames slow wavering does not show, which lowers it. The Sunken Vault from above has 2.25 % by the new count and 6.3 % by the old, at
  eye level 1.90 and 1.4 %. Numbers of the two counts must not be compared; the lab (`--react` at
  frame 300 or later) counts the blocks both ways, over the same 200 frames.

## Programs for scenes without water (2026-12-24)

What water does to rays and probes is a few lines behind a test of one flag. In a scene without water those lines never run, and they still cost
about 0.47 of 18.2 ms in the Sunken Vault: the mere code makes a program slower. So ten programs are compiled twice (`wet_programs` in
`engine/render/CMakeLists.txt`): `x.shader` with `NO_WATER`, and `x_wet.shader` with all that the source has. A source compiled without any macro has
everything. `RealtimeGi` and `Reflections` make both when they are created and choose for each picture by `kRtHasWater`, the flag that the shaders
test as well. Both work on the same buffers, so water may come and go while a game runs.

- Which programs: those whose Metal code changes with `NO_WATER`. These are `gi_cache_light`, `gi_integrate`, `gi_probes_aim`, `gi_probes_filter`, `gi_probes_place`,
  `gi_probes_trace`, `refl_gather`, `refl_rough`, `refl_soft` and `refl_trace`. A new line for water in another program needs that program in the list.
- `glass_gather` changes as well and has one form only: a scene with glass and without water still pays there. The vault has no glass. Not measured (`backlog.md`).
- Measured (M4, radiance mode, 1920x1080 internal and output, still camera, the vault): 18.21 ms, and 18.19 in version ten, which
  knew nothing of water (median of nine captures of 120 pictures each, by turns, memory traffic 1.6 GB/s). No pass is more than 0.01 ms from version ten. With all code in
  one form the two patches for water had brought 0.23 and 0.24 ms, each measured against the state before it.
  Two runs of one version never give the same bits, as threads fill lists in no fixed order. Six runs of 120 pictures each: two of
  version ten differ by 0.036 % per pixel on average, two of the new form by 0.035 %, one of each by 0.038 %; their means are 0.015 % (+-0.009) apart, and no place
  differs for good: the largest difference of a block of 24x24 pixels between the means of six is 0.017 stops, and 0.6 % of the blocks are beyond the 1 % limit of chance.
- The price is the very first start on a machine, when the system has none of these programs yet: the exported vault
  without its ready pipelines shows its first picture after 8.2 s (three copies, 117 pipelines), where version H with 100 pipelines took 6.3 to 7.1 s. As exported it takes 0.44
  to 0.45 s, with 117 pipelines ready and none compiled (`rhi.md`). So it is paid by the editor, by an export without `--all-macs` on another type of GPU, and on Windows,
  which has no ready pipelines. Making only the form that the scene needs first, and the other one in the background, is for the Windows stage.

## Room in the cache, and surfaces that went away (2026-12-23)

The table of cells has 16,384 buckets of 16. With eight figures in motion 9,100 of them were full, and 57,000 requests a picture were refused:
their rays found no light, and the floor's reflections had blotches. Two rules help:

- **A full bucket gives up the cell that was unused longest**, if for more than 32 frames (`kSpared`, not below `active_frames`), one per bucket
  and frame. `make_room` only marks it. `scan` gives it up in the next frame, so nobody reads a cell that changes hands. A split cell stays.
- **A cell whose surface went away starts anew.** When a cell gets a new sample point that does not see the old one, there is a wall between
  them, and the cell splits. Unless the old point has no surface any more (`gone`): then a body moved, and the old light counts for nothing.

Film scene, `radiance`, 1920x1080 internal and output, release, M4, picture 60, two starts per side (measured):

| | before | now |
|---|---|---|
| rays without light, below the figure that fell | 33.0 % | 2.9 % |
| rays without light, whole floor | 14.2 % | 5.6 % |
| error of the reflection below that figure, against the settled picture | 37.0 % | 7.4 % |
| the same, whole floor | 12.2 % | 8.3 % |
| distance of the light on the moving figures to the settled light (three starts) | 9.0 % | 8.4 % |

GPU time: at most 0.04 ms more per frame in the village by day and night and in a hall with one torch, which is within the scatter;
0.05 ms more in the film scene. What remains on the floor are mostly cells whose sample point is hidden from the place that asks (3.4 %).

## Detail levels (2026-12-25)

A model's import cooks up to five simpler versions of each of its parts, each with its error in metres. The error counts positions,
normals and the first texture coordinates, not vertex colours, the second coordinates, tangents or joints, and it is an estimate,
not a bound. The renderer shows each instance with the coarsest version whose error stays under
`render.settings {geometry_error_pixels}` (default 1) at the picture's output size, the same for the picture and for the rays;
0 shows every triangle. A version goes coarser only under 0.8 of the limit, so that a camera at the edge does not switch back and
forth. Skinned figures, see-through, water, flow and terrain pieces stay full.

In a running world what is new, and another version, is shown once the GPU has it, picture and rays at once; until then the last
version stays, or a new thing is not shown. A picture asks for at most ten other versions, finer ones first and the nearest
first, so that after a jump of the camera the others sharpen over about half a second (30 pictures for 300 props). A world that
begins has everything in its first picture, and so do captures. Right after a jump a near thing can show for a few pictures the
simpler version that it had from afar.

A level opens no cracks of its own. Before the levels are made, positions of a part that lie within a millionth of its size
become one: exporters write a seam twice, and often a rounding step apart, and the simplifier knows two vertices for one place
only when their positions are the same. In a mesh of several parts (materials), each of which is simplified by itself, every open edge
of every part stays where it is, so the parts cannot draw apart; this also holds the model's own open rim, and costs triangles.
A mesh of one part has its open rim simplified like the rest, so two such models laid edge to edge, two tiles of ground for
instance, can show a slit between them of about the coarser one's error, which the selection keeps under
geometry_error_pixels. Terrain made in the engine has no levels.

The memory that levels may take. The store that all meshes of the picture share (positions, attributes and indices; it lies beside
the budget of models and textures) is made so that a jump of the camera does not have to copy it: at the first live picture, and
again when the scene gets other meshes, at least (to within an eighth) as large as every mesh of the scene in full and with each of
its levels, up to 192 MB. A scene without levels, and geometry_error_pixels 0, reserve nothing. A device that cannot make buffers
of that size gets the store as large as what is shown needs, and it grows as it goes, at a few milliseconds each time.

## Ground painted by layers (2026-12-25)

`Material.layers` paints up to eight kinds of ground in one material, by weights that the mesh's vertices carry
(`mesh.set layer_weights`, or the materials of a Terrain). The picture is painted pixel by pixel in the geometry pass
(`shaders/gbuffer.slang`, `opaque_layered`) from one small 3D noise texture, made on the CPU when such a material is first
in view. The pattern lies in the mesh's own coordinates, so it moves with the mesh.

- Cost: two reads of the noise where no border is near; a border adds one, a layer whose `scale` is not 2.5 adds two.
  Nothing is bound, made or drawn differently while no such material is in view.
- Rays do not run the pattern. Each vertex carries the mean colour of its two heaviest layers (`ray_scene.cpp`), so
  bounced light matches the screen on average, not patch by patch. Roughness and glow are one mean per mesh there.
- Shimmer, measured on the Mac mini M4 (1920x1080, Radiance, flat board seen from above, camera moved 1 cm, mean change
  of a pixel after shifting the picture back, layers over a plain material): 1.05 at 5 m, 1.19 at 20 m, 1.72 at 60 m.
  Accepted as it is: moved by exactly one pixel, the ground at 60 m changes 0.98 times as much as the plain one, so it
  does not flicker by itself; the 1.72 comes with a shift by a fraction of a pixel, and the excess is 0.09 of 255.

## Requirements on other modules

- **Materials** must provide a constant-cost hit material: base color, emissive, roughness, metallic and opacity, from
  textures or constants. Any material graph is baked to these for ray hits. Baking reports the approximation error.
  A surface that glows and lets light through lights others by what is there of it: its emission times its opacity, or times its
  texture's alpha, or only where it is not cut out. So a flame's picture lights a room as strongly as it is seen.
- **Assets** track unique ray-tracing triangles and overlap, and warn when limits are exceeded. Unique geometry halved
  the diffuse ray rate in the probe test. Ray proxies may be simplified, and are compared with the raster mesh.
- **RHI** exposes one portable operation: an opaque inline ray in compute. Alpha testing, reordering and micromaps are
  optional capabilities. Dispatch must be indirect-capable. Shaders must not assume a wave width.
- **Render graph** owns aliasing, so Radiance's transient memory is shared with other passes.
- **Figures** are one acceleration structure each, not one per mesh; two if some parts cast no shadow or the camera does not see
  them. A new pose is a refit. `ShapeWatch` compares a small tree over the joints' boxes with a new one for the same pose, and
  has the structure built again where rays would meet 1.5 times the box area; at most one figure per picture, the worst first.
  Hidden parts (`MeshRenderer.visible`) stay in it as triangles without size, so that showing and hiding is a refit too;
  only what was hidden at the last build costs another one when it is first shown.
  **Parts that glow** and hang on one joint, such as eyes or a gem, are in the list of emissive triangles that rays are aimed at, like
  any other glowing mesh. `RtPosedGeometry` gives their triangles at rest and the matrix of their joint, which may turn, move and
  stretch them. A pose that only moves them rewrites their places in the list. The table that picks triangles is built again
  only when an area changes by more than 0.1 %, or when parts come or go. `RtChange::glow_moved` says how far a glow went whose
  strength stayed the same: cells then hold on to less of their old light, and it does not count as a switch.
  Known limit: glowing parts that bend, such as cloth, or that hang on several joints, light by rays that meet them by chance only.
- **Scene** reports moved, added, removed and relit regions each frame, to drive cache invalidation.

## Quality settings

`quality`, `standard`, `reduced`, `lite`. Chosen explicitly, recorded in every capture, never changed automatically.
`fast` mode is separate from these: it does not need ray tracing.

## Stage 3 gate

Scene: a two-room interior with about 1 M unique triangles, a small distant window, a door, an emissive panel, a mirror,
a roughness ramp and one moving object, plus overlap and sealed-room variants. Passes to build are listed in section 7.

Limits are fixed here before any result exists.

| Criterion | Pass | Rethink |
|---|---|---|
| Diffuse GI passes at 720p, median of 300 frames | 5.5 ms or less | over 8 ms |
| Ray rate with cache lookup, real scene | 200 Mrays/s or more | under 120 |
| Mean indirect luminance against path tracer | within 10% | over 25% off |
| Error against path tracer, by region | no worse than Lumen's | over 2x Lumen's |
| Sealed-room leak | under 1% of outdoor luminance | visible |
| Light switch to 90% | 15 frames or fewer | over 45 |
| Static camera flicker | no worse than Lumen's | visible boiling |

**How frames to 90 % are counted.** Three counts are in use. Their results must not be set side by side:

| Count | Where | What is counted | End state |
|---|---|---|---|
| Tests | `transport_test.cpp` | mean light of the whole picture, with its sign, in a small room seen where the lamps do not reach | mean of frames 121 to 140 after the switch |
| Lab | `gi_lab --react` | sum with its sign over blocks of 16 x 16 pixels whose light changes by more than a fifth | mean of the run's last 20 frames |
| Gate | recordings of us and Lumen | sum of the absolute remainders of the blocks, without sign, over the recorded picture | mean of the last 8 of 60 frames |

The frame of the switch is number 1 in tests and lab. With the sign, a block that is still too bright and one that is already too dark
cancel each other. Without it both count, and so does all noise. The gate goes by the count without sign.

Measured on an M4 at 1280x720 in `radiance` mode:

- Tests, one run: 11 frames for a lamp that goes off or on; the limit there is 15.
- Lab, stage 3, camera `room_b`, the sun outside the window goes out and comes back, announced, one run each: 16 to 21 frames.
- `gi_lab`, stage 3, camera `main`, the lamp of room A goes off, five starts with other random numbers, median and worst. The end state
  is the mean of the last 20 of 120 frames over all five starts:

  | | sum without sign | sum with its sign |
  |---|---|---|
  | commit 1f37d22 | 39, worst 89 | 36, worst 89 |
  | with a record of its own for every light | 35, worst 96 | 34, worst 95 |

**All three counts are too kind.** They take the last frames of the same run for the end, and the light still falls then. Against a fixed end,
which is the mean of frames 240 to 640 of runs with the lamp off from the start, commit 1f37d22 still has 24 ± 5 % of the change to go after
20 frames and 12 ± 2 % after 118 (`gi_lab`, stage 3, camera `main`, the lamp of room A goes off 60 frames after the start, sum with its sign,
five starts, five more for the end). It does not get to 90 % within 117 frames in the median. When the lamp goes on, the room gets too bright
first: 13 ± 4 % of the change above the end after 20 frames, 12 ± 2 % after 118. A room whose lamp is never switched is 6 ± 1 % of that
change too bright at the later frame, too, so about half of the 12 % does not come from the switch. The numbers above serve to compare
versions with each other. They are not the time the light takes. Fixed ends are the measure from here on.

  **The gate's 15 frames are not met.** Part of the remainder is light that wanders from start to start by 2 to 3 %, before the switch too.
- Gate count, the same switch, one recording each: 36 frames at commit d2ae486, Lumen with hardware tracing 41. With a spread as above, one
  recording each does not tell which of the two is faster.

Results between the columns are reported as such and discussed with the user. The user decided on 2026-12-22 that
Stage 3 does not wait for an Unreal session: it is judged against the path tracer and Cycles, and the two rows that need
Lumen are reported as "not measured", never as passed. A later, optional session (ask the user first) can fill them in.
Until then no claim of matching Lumen is made. Epic lists hardware Lumen on macOS as experimental, so that session captures
both tracing modes if hardware tracing works, and labels them.

## Clean-room and licensing

Study allowed: Capsaicin and FidelityFX Denoiser (MIT), Kajiya (Apache-2.0), with notices if anything is adapted.
Documentation only: SHaRC, RTXGI, NRD, RTXDI, LuxGI. Never: Unreal source or shaders.
