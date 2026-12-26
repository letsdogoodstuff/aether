# Aether architecture

Status: Stage 0 proposal. Rendering sections depend on the open spikes and are marked **pending**.

## Shape

```
 AI clients      CLI       Preview UI      tests
     |            |            |             |
 aether mcp       |            |             |
 (stdio bridge)   |            |             |
     +---- local socket -------+---- in-process C++ API
                       |
              Command registry            schema, permissions, limits
                       |
              Transactions                validate, conflict check, journal, undo
                       |
              Authored world  --fork-->  Running world  <-- physics, animation, scripts
                       |                      |
                       +------ extract -------+
                                  |
                             RenderScene      immutable per-frame snapshot
                                  |
                       fast  <- toggle ->  radiance
                                  |
                             Aether RHI  ->  Metal | DX12 | Vulkan | WebGPU
```

## Modules and allowed dependencies

| Module | Owns | May depend on |
|---|---|---|
| `core` | memory, jobs, logging, IDs, time, errors | nothing |
| `platform` | files, sockets, windows, input, file watching | core |
| `scene` | ECS world, component schemas, serialization, snapshots | core |
| `assets` | registry, import, cache, dependency graph | core, platform, scene |
| `rhi` | device, resources, pipelines, acceleration structures, timing | core, platform |
| `render` | render graph, materials, geometry, shadows, post, `fast` mode | rhi, scene, assets |
| `radiance` | GI, reflections, denoising, reference path tracer | render, rhi |
| `physics`, `animation`, `audio`, `script` | simulation systems | core, scene, assets |
| `nexus` | commands, transactions, journal, socket server | everything above |
| `mcp`, `cli`, `preview` | clients of `nexus` | nexus protocol; preview also uses platform |
| `player` | shipped runtime, inside an exported application | nexus built for shipping, window |

Two rules enforced by the build:
1. `player` links nexus built for shipping: no server, no MCP, no CLI, no compiler. Nothing outside the process can
   give it a command. Only scripts can, and only the commands marked for games; a command that is not marked is not
   registered there, and a test lists the marked ones, so that development commands cannot ship by accident.
2. Only `rhi` backends and the macOS platform layer may include Apple headers, and only `rhi` backends and
   `engine/platform/src/windows` those of Windows. What differs between the systems is a function in `platform`, not an `#ifdef`
   where it is used; tests have `tests/support/system.h` for the same purpose.

### Windows

- Built with clang-cl and Microsoft's library and linker (`cmake/windows.cmake`, presets `windows-release` and `windows-debug`).
- **A game needs a processor with AVX2, FMA and BMI2 (x86-64-v3), and its page in a shop has to say so** among the requirements.
  Not every x64 processor has them, above all older and cheaper ones. There a program ends with exit code 78 and says what is
  missing (`cmake/processor.cpp`, which runs before all else): on stderr, and in a message box if there is no console or one
  that opened for this program alone. The reason for the demand is the fused multiply-add
  (https://learn.microsoft.com/en-us/cpp/build/reference/arch-x64): arm64 has it too, so the compiler can round the same sources
  alike on both. Whether runs are the same on both is not shown by this; it has to be measured.
- Text is UTF-8 everywhere: the manifest (`cmake/aether.manifest`) makes it the code page of our programs, which works from
  Windows 10 1903 on (https://learn.microsoft.com/en-us/windows/apps/design/globalizing/use-utf8-code-page). A path becomes text with `path.string()`; `path.c_str()` is wide there.

## Two worlds

The **authored world** is what gets saved and what transactions change. The **running world** is forked from it at
Play and owned by simulation. Reset discards the running world.

- Without this split, physics writing transforms every tick would conflict with every agent edit and pollute undo.
- Edits made during play go to the authored world and are forwarded to matching entities in the running world, so
  live changes are visible. Fields currently driven by simulation are not forwarded; the result says so.
- Keeping a value discovered during play is explicit: `sim.keep` copies chosen components back in a transaction.

## Frame and threads

- The simulation thread owns both worlds. Commands apply only at the tick boundary, so no system sees a half-applied batch.
- The render thread consumes an immutable `RenderScene`. It never touches ECS storage.
- Imports, shader compiles and pipeline creation run as jobs and are swapped in at a boundary.
- Simulation uses a fixed step. `sim.step` advances exactly N ticks, independent of rendering, for repeatable tests.
- Figures (meshes with a skin): poses are worked out on the simulation thread at extraction, one list of joints per figure in
  `RenderScene::figures`. One compute pass (`skinning`, `shaders/skin.slang`) then bends all vertices whose pose is new into one
  buffer, with those of the picture before beside them for motion, and geometry, shadow maps and rays all read that
  (`shaders/vertices.slang`). A pose has a number; the same number costs nothing.
- When paused and unchanged, the engine stops rendering: `fast` after 128 pictures that show the same, `radiance` after 256,
  because its light needs time to spread. Newer pictures count more at first, so that the light of before does not stay.

## Render modes

`render.mode` is `fast` or `radiance` and switches at runtime. Both read the same `RenderScene`, materials and G-buffer.

| | fast | radiance |
|---|---|---|
| Direct light, shadows, sky, post | shared | shared |
| Diffuse indirect | sky ambient, dimmed by a traced estimate of how open a place is to the sky (`shaders/openness.slang`) and by ambient occlusion from the depth buffer (`shaders/occlusion.slang`); bounce light is **pending** | dynamic GI (`engine/radiance/realtime`) |
| Reflections | sky only; screen space is **pending** | sky only for smooth surfaces; ray traced is **pending** |
| Caches of GI | freed with the first fast frame | resident |
| Acceleration structures (`engine/radiance/rt_scene`) | created for ray-traced shadows and the openness estimate. Without ray queries: shadow maps, and a sky ambient that ignores walls | the same ones |

Imported models are drawn, and traced by rays, at the level of detail that suits their size on screen (`radiance.md`,
Detail levels); made meshes and terrain have no levels. Each submesh is drawn with its own
material, unless the entity or its `MeshRenderer.material` names one for all of it. Textures are uploaded over several
frames: a window shows the material's constants until they arrive, a capture waits for them. Rays (shadows of masked
surfaces, GI) read base colour, alpha, surface and emissive textures, but no normal or occlusion maps.

**Seen by the camera or by light alone.** `MeshRenderer.camera_visible` false leaves a mesh out of the picture and keeps it for
light: the near walls of a room that one looks into. `light_visible` false is the opposite, for rings under figures, outlines,
ghosts, guides and grids: the mesh is drawn and lit, but it is in no shadow map and not in the scene for rays, so it casts no
shadow, gives and mirrors no light, hides no sky, and makes caches of light forget nothing when it moves. The sun's shadow maps are
not stretched to hold it. Ambient occlusion in fast mode works on what is on the screen, so it skips such pixels by a mark in the
alpha of the albedo target. Limits, for a mesh that is opaque: what stands right behind it is not on the screen, so it occludes nothing beside it.
And radiance finds bounced light at points on the screen, of which there are fewer beside it, as beside any object, so that it interpolates over a wider distance.
Beside a box before a corner, bounced and sky light of single blocks of 8 x 8 pixels differs so by up to 10 % of the picture's mean in either mode, and
all light by 2 % in `fast` and 3 % in `radiance`; two pictures of the same scene differ there by 0.8 % and 1.8 %. Averaged over ten pictures it is 7.6 %
in `radiance`, and with four times the pixels each way 1.6 %, with a standard error of 0.3 %. Direct light is the same to the bit [M: 320x200 native, 64 pictures, `tests/render/light_visible_test.cpp`].

**Many lamps behind walls.** With shadows by rays and twelve or more lamps that throw them, tiles of 8 x 8 pixels remember which lamps they saw of late, and a pixel asks only for those that its tile or a neighbour knows
(`shaders/direct_rays.slang`, `engine/render/src/lamp_memory.h`). Something that moves between a tile and a lamp, a lamp that is new or changed, and a surface that the picture before did not show have it ask anew. So light can come late, but none
is left out for good. How it was checked, what it saves and where its limits are: `validation.md`, Many lamps behind walls.

**Unlit surfaces and backdrops** (`shaders/unlit.slang`, `engine/render/src/unlit.h`). `Material.unlit` promises a colour on the
screen: base_color times vertex colours and texture, whatever the light, the exposure and the tone curve; only the vignette is on it.
No factor on light could keep that promise, since the curve ends below white and local exposure differs from place to place. So these surfaces have a
layer of their own, colour and coverage, which is drawn once all light is known and laid over the finished picture in the last pass. The
alpha of the emissive target says how much light they cover, and bloom, local exposure and metering weigh each place by what is left,
so a white sheet neither glows nor darkens what is beside it. Automatic exposure leaves out what they cover, with one exception: where a
backdrop stands, exposure, bloom and local exposure count the sky that would be there, above and below the horizon but without the sun's disk, since
a painted picture before the sky must not change what stands in front. In a live picture the light beside a solid one goes on under it for two
pixels, so that no dark rim appears when the picture is made larger. The layer gathers earlier
pictures by itself, with the same jitter, motion and rules as the light does, so edges are as smooth, also upscaled. Glass and specks before an
unlit surface hide so much of the layer as they cover or are bright. Passes and memory (one target of the size drawn, four of the
size shown, 28 bytes a pixel at native size, 58 MB at 1920x1080) are there only while one is in view, the memory for 300 pictures more.
A picture without any has the same passes and the same bits as before; the 18 pipelines are made with the first unlit surface that comes into view.
Rays meet an unlit surface as matt, of its base colour. glTF's `KHR_materials_unlit` is drawn so.
`MeshRenderer.backdrop` is drawn in that layer as well, always as unlit, where the depth is that of the sky: its vertices are directions
from the eye, so it has no parallax, no far plane cuts it, and its motion is the sky's. The sky behind it goes on lighting the scene and is what mirrors show.
Limits: `Buffer::hdr` is black where they cover it, and the other inspection buffers show only their depth and motion; in fast mode they occlude nothing on the screen;
one that lets something through has no motion of its own, so while it moves over a still picture it may smear for up to 8 pictures; a backdrop
is drawn in the order of its triangles, without depth; an orthographic camera sees it as if it stood around the eye, without motion.

**Surfaces that let light through** (`alpha_mode: blend`) are drawn after the light of the opaque scene is known, over each
other from far to near, into a layer that the last pass lays over the picture (`shaders/glass_pass.slang`, `record_glass` in
`renderer.cpp`). `opacity` scales their own colour and emission; the reflection stays whole down to an opacity of 0.1 and
fades below, and what is reflected does not come through. So a window has an opacity of 0.1 and a roughness of 0. The alpha
of a texture says where the surface is, and what it covers fully is drawn as opaque. Sun and lamps light them as they light
everything, with shadows. The light around them comes from a grid of 32 x 18 x 16 cells over the view, which rays fill from
the irradiance cache in radiance mode, and which holds the openness to the sky in fast mode. It lies no nearer and no farther than
what lets light through in the view. In radiance mode a cell remembers up to 1024 rays, two for each picture. Where its light
changes, and for 120 pictures after a lamp was switched, moved or turned, it remembers 48. A new cell begins again while the cache
does not know what most of its rays hit, for at most 12 pictures, and is darker than right meanwhile. What is read is the mean of a cell and the 26 around it that no wall
hides from it, each as much as it knows, and less and less so from 256 rays on: a few rays that met something bright would show as
a blob after a cut. In radiance mode one more ray
per pixel finds what the nearest layer mirrors, and what the nearest layer sends back in all directions is lit from one
of the four cells of the irradiance cache around the point, by chance and the more often the nearer it is, as the grid is too coarse
far away. A scene without them has none of these passes.
Limits: one mesh part is one step in the order, so parts that cut through each other can be wrong, and so can the triangles
within a part; nothing is bent (no refraction) or tinted by the glass; depth, normal and light buffers of a capture show
what is behind; mirrors, the GI and the shadows on opaque surfaces see them by chance, in proportion to their opacity, so a
thin pane's shadow is grainy while things move. Shadow maps cannot do that: there they block all light from an opacity of
0.5 on. Lamps light a pane exactly. All other light is rough where only the grid gives it, that is in fast mode and on layers
behind the nearest one: where such surfaces are near and far at once, the cells are as deep as 0.4 of their distance, and they lie on both sides of a pane, which
so dims a part of its own light. Measured in radiance mode while the grid lit all layers: for a small glowing sphere 1.5 m from a pane, from eight sides, between 37 % too
little and 69 % too much; for water in the shade of a bridge 25 m away, 75 % too much.
The grid also changes from picture to picture: in the shade under that bridge its light varies by 7 to 9 % (standard deviation over 60
pictures of a still view). Smooth water and glass show that where `reflections` is off, as they mirror the grid then.

**Water** is such a surface too: `Material.clear_depth` above 0, on a mesh of its own over the ground (`shaders/water.slang`).
What lies below is tinted by the way through the water; where that is long, `base_color` is what one sees. A colour goes less far
by as much as `base_color` is darker in it, so shallows are greener than deep blue water. The water casts no shadow of its own, as
what it takes from the light is in its tint. Its colour comes from inside: shadows on it are found at a point some way below the
surface, by chance as deep as light comes from, so they are soft on clear water and sharp on murky water, and waves only show in
what is mirrored and in what they shift. `foam` (0 to 1, only on water) covers it with drifting patches of white where it is
less deep than five times `wave_height`: at the shore and around what stands in it. It is 0 by default. `wave_height` gives it
waves of 14 lengths, each as fast as in deep water. They are in metres of the world and move with the time of the simulation, so
they stand still in the editor and while it is paused, and the same time gives the same picture. They only turn the normals: the
surface itself stays as it is. What is too fine for a pixel makes the mirror rougher instead. Faces steeper than 45 degrees have
no waves: they are a cut through the water, as at the edge of a model of a landscape. Limits: in fast mode water mirrors sky and
ground only, so a bright line can show where a thing stands in it; seen from below it only mirrors, without fog under water; no
light patterns on the ground. A model whose water is one of several materials needs settings by material name in its import.
Its light in the shade is a little different in every capture: under a bridge in a village, in radiance mode at 1600x1000 with 192
frames, what it sends back itself was 11 % too little to 14 % too much in red, 2 to 8 % too much in green and 1 % too little to 3 %
too much in blue, against Cycles; in the sun 2 to 3 % too little. That red is a fiftieth of the blue beside it. In that shade a still
view also flickers more than ground does (radiance, 1600x1000, standard deviation over 60 live pictures, median and 90th percentile):
2.6 and 4.3 % without the mirror, 0.5 and 0.8 % on the ground beside it, and 8.5 and 13.5 % with it, where waves mirror leaves and sky
by one ray per pixel. That is not good enough: the goal is at most 1.5 times the ground without the mirror, so 0.8 and 1.1 %, and 3
times the ground with it. The wider limits in `glass_test.cpp` only keep it from getting worse.

**Rays of the GI and of mirrors** see level water with the eye's own formula (`through_water` in `clear_water.slang`): what lies below,
tinted by the way from the surface to it, or the water's colour, or the open sky that the surface mirrors, one of them by chance. So light
beside a pool has the colour of the pool and not that of its dry bottom. Level water is an instance of its own in the ray scene, with the mask
`kRtMaskWater`: a ray is traced without it, and where a scene has water a second time against water alone, up to what the first one found
(`rt_closest_wet`). The path tracer does the same, but follows what the surface mirrors. Lamps and the sun light what lies below as if it
were dry, for rays as for the eye, and 0.3 of the rays that come from below the surface stop at it. Limits: rays see no foam and no waves on
level water, of several level waters in line only the first, in its mirror the sky without the sun and without what stands around, and
water that glows or hangs on a figure as before, by chance at an opacity of 0.3 however deep it is. The sun throws no light patterns
(caustics) through water or off it. A falling sheet before a pool dims it by the share of light that it stops.

**Flowing water:** `Material.flow` (metres per second, 0 by default) takes the waves and the foam of level water along, towards rising
V of the mesh, so a river follows the texture coordinates of its mesh round every bend; `asset:plane` runs towards its +Z, and a
negative value turns the stream round. Give a river V in metres along its course: today only the direction of V counts, later its
spacing may say where the river runs faster. Where V is the same all over a mesh, level water stays still, with an issue. A pattern is
carried about three waves far and then replaced by another, of which two take turns, so that bends do not tear it. The speed is the
same everywhere on one material.

Where such water is steeper than 45 degrees it is a **falling sheet**, whatever V says: white streaks between clear water, 0.1 m thick at
the upper edge. It leaves that edge with `flow` and gets faster as gravity makes it. That draws the streaks out, turns more of it white
and tears thin gaps into it, through which the rock shows; the sides (U of 0 and 1) are torn. Where it arrives, `foam` says how white
the water becomes: on the sheet, and on any water around its foot, 0.4 m and a quarter of the height wide. Small waves run off
from there as well, 1.5 m and half the height far. That water has to lie within 0.5 m of the height of the lower edge and needs neither foam nor waves nor a flow of its
own. The renderer finds the falls in the mesh (stretches at least 0.3 m high, `engine/render/src/falls.cpp`), so one mesh may run
level, fall and run on. It takes the four nearest to the camera; farther ones fall at an even speed and leave the water below as it
is. Motion vectors follow foam and streaks, so that averaging over pictures does not smear them. A falling sheet mirrors nothing sharp and
sends no ray for it. Where sun and lamps have ray-traced shadows it sends one ray for each, and in radiance mode water behind it sends one instead of
two. Spray is not part of it: that is for specks. The rays of the GI and of mirrors meet every falling sheet, also those far away, as white
and as dense as it is there on average over its streaks (`mean_colors` in `falls.cpp`, by vertex, so a sheet needs a few rows of
them). Limits: a mirror shows a falling sheet without its streaks; and between two ticks of
the simulation the waves of water without `flow` stand still, unless something else in the scene is on its way.

`asset:tiles` as `base_color_texture` is built in, for ground of any size: tiles of 1 m with a stronger line every 10 m, and
the floor of a new scene has it. The pattern is computed in metres of the world (`shaders/tiles.slang`) and averaged over
one and a half times what a pixel covers, so that far lines do not crawl. Its mean is 1, so `base_color` stays the mean colour.
Limits: on an object that moves the tiles slide, and rays (GI, reflections) see the mean, so mirrors show no joints.

A surface with `Material.emissive_lights = false` looks bright to the camera and in smooth reflections but lights nothing: the glass
of a lamp or the flame of a torch that has a light of its own. Its reflection fades from roughness 0.35 on and is gone at 0.5. Rough
surfaces spread it so far that it is light and no longer a picture, and the highlight of the lamp already is that light: beside a torch
in the Sunken Vault both were equal within 4 to 8 %, so together they counted it twice. GI and path tracer follow the same rule. It
needs a lamp as bright as the glow. For a sphere of diameter d around a light of F lumens that is F / (pi d)^2 nits: 1500 lm in 0.42 m
are 860. What has no such lamp should light by itself.

Known limits of ambient occlusion: right beside an object that moves fast (seen at 4 m/s) its contact shadow is slightly
banded, and while the camera turns it adds flicker (window_room at 20 degrees per second, 1920x1080: 2.3 of 255, without it 1.4).

Memory, measured on 2026-12-23 on a Mac mini M4 (`phys_footprint` of the process; village with DamagedHelmet, Lantern and
FlightHelmet, window of 1920x1080, native, before any of the savings below):

| | footprint | allocated by Metal |
|---|---|---|
| `radiance`, 4 s after switching to it | 1,255 MB | 740 MB |
| the same, right after recording a video | 1,304 MB | 765 MB |
| the same, 10 s later | 967 MB | 722 MB |
| `fast`, 10 s after switching back | 678 MB | 484 MB |

In `fast` the render targets take 236 MB (100 of them two histories in rgba32_float), textures 124, CPU memory in large blocks
108 (probably copies of the models), the heap about 50, upload memory 35. `radiance` adds 246 MB, the largest part `gi links`
with 67. Estimate after the savings that are planned (histories, copies, upload memory): 490 MB and 780 MB. The goals are 400
and 700 MB; the first needs textures streamed by the size at which they are seen.

The engine never changes mode by itself. If radiance is unsupported, the request fails with `capability_missing`.
Each capture stores mode, resolutions, settings hash and accumulated frame count.

### Fewer pixels drawn than shown

`resolution_scale` in `render.settings` (0.5 to 1, default 1) is the share of the output's width and height that is drawn, in
both modes, windows, captures and recordings. Only a user or a command changes it, never the engine. Every answer, title and
record states `internal_size` and `output_size`.

- Geometry, light, GI and ambient occlusion have the drawn size. Bloom, exposure, local exposure and the tone curve have the
  output's, so they look the same at any scale.
- At rest textures are read with the footprint of a pixel shown (`texel` in `shaders/gbuffer.slang`), which gives them the
  detail of the native picture. While something moves only the mip level is that fine, because more would flicker.
- Known limit: ambient occlusion in Fast looks through whole pixels, so its reach depends on the drawn size. At 1080 lines the
  still picture differs from the native one by 0.33 of 255 (RMS) at 2/3 of the size and 0.60 at half, against 0.18 and 0.27
  without it.
- What moves is upscaled by MetalFX, what rests by our own accumulation, and every record names the `upscaler`: `metalfx`, `own`
  or `none`. Captures only use ours. Where there is no MetalFX, ours does both.
- `shaders/upscale.slang` gathers the pictures at the output's size: each drawn pixel is one sample, somewhere between the pixels
  shown, at another place in every picture. At rest a sample counts for the one pixel that it lies in, so the picture converges
  to the native one; it needs 1 / scale² times as many pictures for it, and so long the window goes on drawing.
- Ours takes over with the 8th picture that shows the same, starting from MetalFX's, and gives way over 4 pictures when something
  moves. `upscale_test.cpp` holds the largest step from one picture to the next to at most 1.1 times native's.
- MetalFX has a scaler for each size, and making one takes 0.1 to 0.35 s. While a window changes its size ours draws, and the
  scaler is made on another thread (`metalfx.h`). After a cut the first picture waits for it, so whoever needs the same pictures
  every time begins with a cut. If MetalFX fails or is not there, ours goes on: `window.status` says why (`upscaler_problem`),
  and `render.settings`, `window.record` and `capture.video` in real time warn (`metalfx_unavailable`).
- Why both: camera and objects in motion, Radiance, 1280x720 to 1920x1080, error against supersampled pictures (RMS of 255):

  | | native | MetalFX | ours |
  |---|---|---|---|
  | thin lines | 3.46 | 3.63 | 5.30 |
  | leaves | 5.57 | 6.13 | 7.91 |
  | fast object | 2.90 | 4.28 | 5.49 |
  | small glossy things | 2.13 | 2.70 | 2.78 |
  | outdoors, camera turning | 1.41 | 2.08 | 2.05 |
  | lit room, camera turning | 1.07 | 1.44 | 1.28 |
  | glowing edges | 2.96 | 6.15 | 4.81 |

- Known limits in motion: glowing edges have twice the error of native; very fine shadow lines break into false dashes.
  From 1600x900 MetalFX takes 2.0 ms, from 1280x720 1.8 ms and ours 1.0 ms from either, so 1600x900 saves little.
- What it saves: the village by day with the camera orbiting, Radiance with reflections, shown at 1920x1080 on a 100 Hz
  display. Mac mini M4, release, even pace off, 2026-12-23, engine code of d2ae486 (tree 0a4a441, before 1f37d22). Median of 3
  rounds of 1.5 s by turns, each upscaler in a process of its own. Native was measured in both processes as a control. CPU
  memory traffic at most 4.9 GB/s.

  | Drawn | Upscaler | GPU time | Rounds | Rate | 1% low |
  |---|---|---|---|---|---|
  | 1280x720 | MetalFX | 9.73 ms | 9.76, 9.65, 9.73 | 91.3 fps | 49.9 fps |
  | 1280x720 | ours | 9.35 ms | 9.35, 9.48, 9.32 | 99.9 fps | 99.7 fps |
  | 1920x1080 | none, process of MetalFX | 15.00 ms | 15.81, 14.82, 15.00 | 62.9 fps | 33.3 fps |
  | 1920x1080 | none, process of ours | 14.90 ms | 14.90, 14.77, 14.93 | 66.0 fps | 49.9 fps |

  So MetalFX costs 0.4 ms more here and stays the upscaler of what moves, for its sharper picture. Assumption, not measured: its
  rate is that much lower because its frames are closer to the 10 ms of a refresh, so that more of them miss it.
  Not measured again since as a whole. All GI passes together, 1920x1080, lab, 2026-12-23: village by day 6.55 ms, stage3 7.99 ms;
  before the aimed rays, tracing and gathering were cut to what a frame needs, 7.42 and 8.88 ms.
- In captures, `final` and `hdr` have the output's size and all other buffers the drawn one.
- New passes take their size from `targets.width` and `height` or `frame.size`, never from the request.

## From light to the screen

Everything before the last pass is in cd/m2. A new scene must look right without settings, so these defaults belong together.
`tests/render/default_look_test.cpp` holds pictures of five scenes in both modes (the night only in fast mode so far) against stored ones and fails when any changes:

- **Exposure** is automatic; `Camera.manual_exposure` keeps `exposure_ev100` instead. It reads the picture as Unreal 5.8 does by default,
  which was measured on glowing panels and checked on Unreal's own pictures (docs/research/default-look.md): the darkest and the brightest
  tenth do not count, and the mean of the rest in stops becomes middle grey. `measure` in `shaders/display.slang` takes 160 x 90 samples of 16
  pixels, `engine/render/src/metering.h` does the rest. Every place in the picture and every kind of surface counts alike.
  - Brightness is the mean of the three channels, not luminance, so blue skies count more than the eye gives them.
  - `kDarkEnd` -9 (0.002 nits, EV100 -6): what is darker is black and does not count at all. So a torch-lit hall is exposed for what the
    torches light, however much of the picture is black.
  - Nothing is fitted to pictures except where between EV100 -7 and -5 that end lies.
  - The picture alone decides: a wall of one colour is middle grey, be it white in little light or black in much. Unreal does the same.
  - `kEvening` 5.32, `kFollowsNight` 0.7: under a sky, below the light of a dim room (about 150 lux), exposure follows only 70 % of the way, so
    that night looks darker than day. A choice, not a fit: Unreal's rule follows fully, which shows moonlight as bright as day.
  - `kLampStops` 2.46: where light sources are all there is to see they are shown 2.46 stops above middle grey, as lamps. Also a choice; one
    twentieth of the picture that is lit by something is enough for Unreal's rule.
  - `kDarkest` -5.46 and `kBrightest` 18.54 bound it before the 70 %: from a quarter of moonlight, below which it gets black, to twice the sun on snow.
  - It adapts at 4 stops per second towards more light and 2 towards less, because eyes also take longer to get used to the dark.
  - The first picture after a start, a scene load or a cut has the exposure that belongs to it. In the beginning of a world exposure goes along
    without delay: as long as models or textures are loaded that the world named when it was new (`RenderScene::awaits`), and for 64 pictures
    while light spreads under a sky or with global illumination. What a running world loads later is light that changes. After a black
    picture the first light gives the exposure.
  - **A game that goes from day into a dungeon changes light and `exposure_ev100` in the same tick.** A fixed exposure that opens by 6 stops
    (`kCoarse`) or more from one picture to the next is a cut, and the light in the world starts over. Else it would show what is left of a day
    that was switched off, of which a thousandth is still white at night. If the exposure opens a tick before sun and sky go off, that cut comes
    too early: walls and floor stay white for a second and are still too bright after six [M, an open board from EV100 13.8 to -0.7, Radiance
    mode, 480 x 270 internal and output, at 60 pictures per second]. The other way round costs only one dark picture. An exposure that glides,
    opens by less or closes keeps the light, and so does automatic exposure. So a day that ends under a gliding exposure lingers as before.
  - The first picture of a world waits for all of its textures that can be read, and until all of its geometry is in the scene for rays; later
    they come in over several pictures. Surfaces are mostly white without their textures, and lamps would shine through the walls that are
    missing: exposure would start with that. The wait for textures ends after 5 seconds; `LiveResult::missing` then names them, and the window
    logs it.
  - **Night only under a sky.** `Camera.night_darkness` says how much of `kFollowsNight` holds, 0 to 1. By default, -1, it is all of it in
    scenes with the sky of a sun and none in those without: a dungeon, a cellar, a product on black. There exposure follows lamps
    fully, as in Unreal, whose pictures of a room lit by torches were 0.9 to 1.4 stops brighter than ours before. Unreal's village at night
    is washed out by the same rule, so that is not copied. A sky of one colour (`SkyLight.nits`) is no night. It goes by the scene and not by
    the view, so nothing gets brighter when somebody looks down at the street; a dungeon below a night landscape needs a 0 at its camera.
    When a sky comes or goes, exposure adapts at the speed above.
- **Tone curve** `filmic`: set to what Unreal 5.8 shows by default, measured on 256 glowing cards (docs/research/default-look.md): the
  Academy's ACES 1.3 SDR transform, 1.54 stops brighter, with the Academy's cure for violet blues at 0.6 and a step that moves bright,
  strong colours towards wider primaries, by saturation and brightness. It is within 0.71 of 255 of the cards on average and 14.4 at
  worst. Of the 1.54 stops one is Unreal's default compensation and 1.45 times is what grey cards were shown brighter still.
  Both are part of the curve, so `exposure_compensation` stays 0, and a number for the exposure shows what it shows in Unreal.
  At the EV100 of its light, a grey card (0.18) is shown as 169 of 255; automatic exposure shows it as 167, and as 175
  with the default vignette in the middle of the picture, which makes up for the darker corners [M: 320x180, `fast`, an even floor].
  `tests/render/tone_reference.py` compares and fits; `engine/render/src/image.cpp` holds a copy for the CPU.
- **Bloom** (`bloom`, 0.05; 0 is off) spreads that share of all light around where it comes from, over seven octaves of
  distance at 1080p. There is no threshold and no clamp on bright pixels: the filters pass on the light they get, so the picture
  is as bright as without, and what is small and bright moves smoothly. `shaders/bloom.slang`, `engine/render/src/lens.h`.
  For that, a highlight must not be thinner than a pixel, or a few samples of it would each light up the picture around. So the
  highlight of direct light gets a core as wide as the normal turns within the pixel, at most that of roughness 0.38. It keeps its
  light, and outside the core nothing changes, so the sun on a small ball stays a point (after the geometric specular antialiasing
  of Tokuyoshi and Kaplanyan 2019; `turns` in `shaders/gbuffer.slang`, `ggx_in_pixel` in `shaders/brdf.slang`). The stored
  roughness, which reflections and GI read, does not change.
- **Local exposure** (`local_exposure`, 0.2; 0 is off) takes back that share of the stops between an area and middle grey, so
  that a dim room and its sunny window both show detail; contrast within an area stays. A guided filter on cells of 12 pixels at
  1080p finds the areas and follows their borders. `shaders/local_exposure.slang`. A share of 0.6 of the areas (`local_exposure_blur`) is a plain
  blur of the same cells, whose standard deviation is 0.05 of the picture's width (`local_exposure_blur_width`): shadows smaller than that
  keep their depth, and borders of areas get faint halos. Unreal mixes the two as well; the share is its default, the width is measured from its pictures
  ([validation.md](validation.md)).
- **Vignette** (`vignette`, 0.85; 0 is off) is that share of the natural falloff of a 35 mm lens: two fifths of the light in the
  corners, nothing in the centre. Metering looks at the picture before it, and automatic exposure makes up for what it takes from the
  picture as a whole, 0.17 stops at the default. A set exposure stays as it is.
- **Sun** 100,000 lux, and with it a computed sky. `color` is that above the air, so a white sun shines warm and shadows are
  blue; `lux` is what reaches the ground from overhead, and 1.142 times that is above the air. `SkyLight {}` changes nothing:
  `intensity` scales that sky, and `nits` puts a uniform one in its place. `scene.new {"content":"default"}` makes a floor, a
  sun with its sky, and a camera.
- **The light of the visible sky** falls on matte surfaces as it is seen. `SkyLight.diffuse`, 1 by default, scales it for matte surfaces, what scatters inside water, and GI,
  for a look with deeper shadows. The default was 0.75 until 2026-12-24, by a mistake in measuring ([validation.md](validation.md)). Mirrors, water and gloss show all of the sky;
  without traced reflections rough gloss takes the dimmed light too. The path tracer follows in the same places (`RtSky::diffuse`). The ground under
  the computed sky sends back 0.402 of the light, as Unreal's.
- **A sun that moves** by up to 0.1 degrees from one live picture to the next (6 degrees per second at 60 FPS) takes its light and
  shadows along at once. The tables of the sky follow in parts: background, sky light and reflections of the sky are 12 pictures
  behind (0.2 s at 60 FPS), move without steps, and end at exactly what is made at once. That costs 0.45 ms per picture on the GPU
  instead of 2.1 (M4). All at once is made for a sun that moves faster, another time of day, a cut, and every capture.
  `prepare_sky` in `engine/render/src/renderer.cpp`, `shaders/sky_blend.slang`.
- **Clouds** (`SkyLight.cloud_cover`, the share of the sky, 0.16; 0 is off, 1 covers all) are heaps between 1.5 and 3.5 km in the computed sky. They light the scene and are mirrored
  as they look: background, sky light, reflections and rays read the same clouds. They drift with the simulation and stand still
  in a pause and in captures. They do not shade the sun yet. `shaders/cloud_layer.slang`, `engine/render/src/clouds.h`; costs and
  sources in `docs/research/clouds.md`.
- **Air** (`aerial_perspective`, 1; 0 is off) is that of the computed sky, now also in front of surfaces: distant ones take on
  the sky's colour. `SkyLight.visual_range` is how clear that air is, for the sky, the sunlight and what lies behind the air
  alike; the tables of the sky are computed again when it changes. Its default, 215 km, is very clear air, the haze that Unreal's
  default has: shadows are deep, and at 3 km 97 % of the contrast is left. 54 km is a slightly hazy day: brighter shadows, a
  whiter sky, and 85 % at 3 km. The component `HeightFog` adds haze or fog that thins with height, lit by the sun and the sky.
- **Haze near the ground** is there by default with a computed sky, as in Unreal's template: it takes 0.8 per km at the ground, thins by
  a factor of e every 70 m of height, begins 15 m from the eye and is whole from 75 m. It sends as much as white level ground would under the clear
  sky without the sun, the same in all directions. It hides what lies below the horizon, for the eye and for the light that comes from there, so an open scene without far ground is
  not lit from below by a second, sunlit earth. A `HeightFog` replaces it, and one with `density` 0 removes it and keeps the air of the sky;
  `aerial_perspective` 0 turns off both. Scenes with a uniform sky, or none, have no such haze.
- **How the air is computed.**
  What passes is computed exactly for each pixel, and the light that the air sends comes from a grid of 32 x 32 directions and
  16 distances (after Hillaire, EGSR 2020): `shaders/air.slang`, `shaders/aerial.slang`. The first 100 m stay clear, so that dark
  rooms do not glow; `HeightFog.start` sets that for fog.

  ![The default scene with towers at 60, 120, 250, 500, 1000, 2000 and 3000 m, at a visual range of 54 km, without and with fog](images/height-fog.jpg)

  Not there yet: shadows and lamps in the air, and air for rays. A reflection, or light that bounces, comes without the haze
  between the two surfaces. By the same model, at the horizon of the default scene with a visual range of 54 km, as display values of 255:

  | Reflected | distance | no fog | visual range 20 km | 8 km |
  |---|---|---|---|---|
  | black surface | 100 m | 0 | 0 (4 if `start` is 0) | 0 (12) |
  | black surface | 1 km | 14 too dark | 53 | 88 |
  | grey card in the sun | 1 km | 1 too dark | 3 | 5 |

  The air is seen as from 100 m above the ground, as the sky is, wherever the camera is: from an aeroplane there is too much of it.
- **Specks**: the component `Particles` lets embers, drops, dust or leaves come out of an entity. None is stored: where number n
  is follows from n, the entity's ID and the time of the simulation (`RenderScene::seconds`), in `shaders/specks.slang`. So the same
  tick gives the same picture bit for bit, whether the run reached it or a capture jumped to it. In the editor, where the time is 0,
  they stand still as if they had always run. Each is a disk drawn out along the way of `stretch` seconds, over the finished light.
  One that is thinner than 1.4 pixels is drawn that wide and as much fainter, so its light stays the same and does not flicker.
  With `emissive_nits` above 0 they add light; with 0 they are matt balls, which the sun and the lamps light with a traced shadow
  each, and in radiance mode the light around. Height fog and the air lie before them.

  Their edges are smooth as they are drawn, so they need no filter over time, and one would smear them. How they stay out of it:

  | Picture | Specks are drawn |
  |---|---|
  | live, full size, or scaled by our own upscaler | in the render pass that puts the frame together (`drawn` in `resolve.slang`), so that nothing is stored and loaded again. A second target of 8 bits says where only this picture counts: at a speck and three pixels around it |
  | live, scaled by MetalFX | over what MetalFX makes, at the full size, before bloom, exposure and the tone curve |
  | captures | onto the layer of glass, which is then laid over each frame |

  Light that is left in moving pictures of 640 x 360, against a still one of the same moment, in linear light (`specks_test.cpp`):
  0.99 at full size, 1.00 over MetalFX at the scales 0.67 and 0.5, 0.96 with our own upscaler. MetalFX itself left 0.46, also when
  it was told where they are, which is why they are drawn after it. While the eye turns past a pillar the light stays within 2 %
  from picture to picture, also of specks a fifth of a pixel wide, and an ember has the same colour at full size and scaled within 0.3 %.

  Limits: glass and water in front of a speck do not dim it. They go rigidly with their entity, so a torch that is carried does not
  leave its embers behind; another `rate` deals all of them anew. They light nothing, cast no shadow, fly through walls, and rays do
  not know them, so mirrors do not show them. A scene has at most 16,384 at once, counted as `rate` times `lifetime`; what is over
  is not drawn, and captures and videos say so. With `shadows=maps` lamps reach matt ones through walls, which a capture says too.
  Opposite a white wall matt ones 40 m from the eye get 0.8 to 0.9 of the light that it sends in radiance mode (1.09 times as
  bright as opposite a black one, 1.10 is right). 2,000 embers add 0.08 to 0.14 ms to a live picture in both modes, at 1920 x 1080
  drawn in full or at 0.67 (M4, each picture alone: `measure: 2000 embers`), and 2,000 matt ones 0.12 to 0.21 ms in fast and 0.33
  to 0.39 ms in radiance mode, because that also gathers the light in the air. Without specks there is no pass, and in fast mode
  the picture is the same byte for byte.
- **Local air**: the component `FogVolume` fills a box or a ball with haze or mist: a dusty hall, the spray of a waterfall. A grid
  of 160 x 90 columns and 40 slices over the view holds it, with slices at even steps of the distance's logarithm from 0.5 m on.
  Each cell traces one shadow ray per picture, to a lamp or the sun picked by the light that it would give there. That is averaged
  over time and moved with the view. The light around comes from the grid that glass uses, which is an average already, and is
  read anew in every picture. How dense the air is comes fresh in every picture, so puffs that drift leave no trails. Then each
  column is summed from front to back, and `through_air` in `shaders/air.slang` reads it for everything drawn: solid surfaces, the
  sky, glass, water and specks. `shaders/local_air.slang`, `shaders/local_air_grid.slang`, `engine/render/src/local_air.cpp`.
  After Wronski, "Volumetric fog" (SIGGRAPH 2014, https://bartwronski.com/publications/) and Hillaire, "Towards Unified and
  Physically-Based Volumetric Lighting in Frostbite" (SIGGRAPH 2015, https://advances.realtimerendering.com/s2015/index.html).
  Without a `FogVolume` in the scene there is no pass and no memory; with one, 14 MB.

  Limits: reflections and bounced light do not have local air. It dims what is seen through it, but not the light on its way to it
  or to a surface: what is scattered out of a beam mostly goes on forwards. All of it scatters alike (Henyey-Greenstein, g = 0.3).
  Detail finer than two cells, about 24 pixels at 1080p, is blurred. At most 32 volumes are drawn at once, the nearest, and a
  capture says how many are left out. With `shadows=maps` lamps light it through walls, which a capture says too. A room of 6 x 3
  x 9 m full of haze with 7 lamps adds 0.50 to 0.54 ms to a live picture in fast and 0.73 to 0.90 ms in radiance mode, the grid of
  the light around included; with puffs 0.74 to 0.79 and 0.94 to 1.17 ms (1920 x 1080, M4, each picture alone: `measure: a room
  full of haze with 7 lamps`). Live pictures trace every other cell by turns, and a cell remembers 24 pictures. Beside a white
  wall haze is 1.16 times as bright as beside a black one, as calculated; in even light it sends on what it takes away within 1 %.

## Live reload

| Change | Mechanism | On failure |
|---|---|---|
| Shaders | recompile in the background, build pipeline, swap at frame boundary | keep old pipeline, report diagnostics |
| Luau | new environment, `on_reload(old_state)` hook | keep old script |
| Materials, textures, models, config | file watch, reimport, handle stays stable | keep old asset |
| Gameplay C++ | versioned C ABI library, state serialized by schema and migrated | keep old library; nice-to-have |
| Core C++ | rebuild and restart; authored world and camera restored; MCP bridge stays connected | old binary is retained |

## Weight budget, tracked from Stage 1

Tracked on every build: Player binary size, startup to first frame, idle CPU and GPU, resident memory for an empty
scene, clean and incremental build time. Limits are set from the first real measurements, then only tightened.

## Open decisions

| Decision | Waiting on |
|---|---|
| Radiance pass layout and budgets | decided in `radiance.md`; Stage 3 proves or rejects it |
| Diffuse indirect method for `fast` | cost test of an irradiance field without ray-tracing hardware |

## Export

`aether export --out DIR` (command `project.export`, `engine/nexus/src/export.cpp`; what is one system's alone in
`export_macos.cpp` and `export_windows.cpp`) writes `<title>.app`, on Windows the folder `<title>`:

- `Contents/MacOS/<title>`, on Windows `<title>.exe`: the player (`engine/player`), built beside `aether`.
- `Contents/Resources`, on Windows `data`: `game.json`, `game/` (scenes, settings files, and the sounds, fonts and other
  files that they and the scripts name), `cooked/` (models and textures, with `index.json`; no sources), `scripts.json`
  (the compiled scripts), `shaders/`, `LICENSES.txt` (built from the dependencies' own texts,
  `engine/player/CMakeLists.txt`).
- The window shows at once, with the game's name, or the picture that `project.json` names, and three moving dots:
  `"loading": {"image": "art/title.png", "background": "#101218"}`, both optional, or in place of the picture
  `"ui"`: a screen of its own, a tree as a script's `ui()` returns it. No script runs for it. The renderer draws unseen on another
  thread until all of the world is in its picture (`ViewerDesc::loading`); a first change to radiance mode is made ready
  the same way while the game goes on in fast mode.
- `pipelines/`: the renderer's pipelines, compiled by Apple's `metal-tt`, so that the first start does not have to. For the type of
  GPU of the Mac that exports; with `--all-macs` (`all_macs`), as for a release, for all from M1 to M5. Without that tool, or if
  anything goes wrong on the way, the export goes out without them and the game compiles on its first start; the answer's
  `ready_pipelines` is false then, and `pipelines` says why and how to get the tool. No pipeline depends on a scene, so the list is
  `Renderer::make_all_pipelines` and nothing is drawn for it: whatever makes a pipeline later than the renderer's creation has to be
  in it. The test `render.ready` fails if a shader of the engine is in no pipeline of the list, or if a scene with
  everything or a plain one needs a pipeline that is not. `rhi.md` has the rest.
- Saved games, the log and the asset cache go to `~/Library/Application Support/<id>`, on Windows to `%LOCALAPPDATA%\<id>`
  (`platform::application_data`), the unpacked pipelines to `~/Library/Caches/<id>`. Nothing is written into the app.

On Windows the program needs files of Microsoft's beside it: the C++ runtime (`msvcp140.dll` and four more, from
`VC\Redist` of Visual Studio) and `D3D12\D3D12Core.dll` of the DirectX 12 Agility SDK. The answer names them under
`"libraries"`, each with its licence. Microsoft's terms for the second ask that whoever plays the game agrees to terms that
protect Microsoft as they do: the game's maker has to see to that. A debug build cannot export there, as nobody may hand on
Microsoft's debug runtime.

An export replaces the application of an earlier one as a whole. What somebody has put into its folder by hand, a readme or a
`steam_appid.txt`, is gone; `export.json`, `"include"` takes files along each time, but only into `game/`, not yet beside the
program.

A title has to suit both systems: no `/ \ : * ? " < > |`, no dot or space at its end, no name of a Windows device.

A file is found when a string in a scene or in a compiled script names it, or begins its name up to a folder
(`"sounds/step_" + n`). What a name computed otherwise needs goes into `export.json`, `"include"`; `--check
recording.json` (what `sim.recording` answered) plays it in the app and fails on any warning, in a window that
does not take the keyboard, on the display that `--display N` names (0 is the main one).

The app is signed for this Mac alone (`codesign --sign -`): the signature seals its files, and names no developer.

Not done: signing with a developer account and notarising (a downloaded copy is stopped by Gatekeeper; Developer ID,
`notarytool` and stapling would change only `export_macos.cpp`), an icon (an `.icns` and a key in `Info.plist`; on
Windows a resource of the program). On Windows an exported game has not been played yet: what it writes is tested, its
window is not. And files of the developer's beside the program, which `"include"` cannot put there.
