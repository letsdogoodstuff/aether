# Backlog, ownership and acceptance

The lead (main session) owns shared interfaces, integration, commits and stage sign-off. A reviewer never reviews its own work.

| Role | Tier | Owns |
|---|---|---|
| Lead | Opus | architecture, interfaces, integration, `docs/architecture` |
| Lighting | Opus | `engine/radiance`, path tracer, denoising |
| Rendering | Sonnet (Opus review) | `engine/rhi`, `engine/render` |
| Core | Sonnet | `engine/core`, `engine/platform`, `engine/scene` |
| Nexus | Sonnet | `engine/nexus`, `mcp`, `cli` |
| Systems and assets | Sonnet | physics, animation, audio, scripting, assets |
| Quality | Opus for lighting and RHI, Sonnet otherwise | independent review, regression tests |
| Mechanical | Haiku | test scenes, boilerplate, formatting |

## Stage 0: research (done, 2026-12-22)
- [x] Lumen report, Radiance design, algorithm comparison, dependency audit
- [x] Slang and RHI evaluation, architecture, command API, MCP design, validation method, risks
- [x] Ray-tracing throughput spike

## Stage 1: programmable core
- [x] Core and scene foundation (independently reviewed, defects fixed)
- [x] RHI interface and Metal backend: device, buffers, textures, pipelines, barriers, timers, offscreen target, readback
- [x] Shader build, reflection, conformance tests
- [x] Nexus: registry, batch, transactions, socket server, generated schemas, crash recovery (review pending)
- [x] CLI and MCP bridge that survives engine restarts (review pending)
- [x] Minimal lit renderer, capture command, headless and SDL3 window modes

Accepted when the six checks in `command-api.md` pass, sanitizer runs are clean, a scene is built and captured through
MCP by the lead, and size, startup and idle use are recorded. Deliver images and a video.

## Stage 2: raster base and Fast mode
- [x] G-buffer with motion vectors, PBR materials
- [ ] Texture memory shared between passes (1,421 MB measured in the village; goals: Radiance below 700, Fast below 400)
- [x] Sun and lamp shadows, sky, ambient occlusion, HDR, exposure, tone mapping, temporal antialiasing
- [x] glTF and texture import, asset registry
- [x] A saved scene finds its models by itself after a restart, and says which are missing
- [x] Import settings other than the defaults survive a restart (`<file>.import` beside the source)
- [ ] File watching, shader hot reload
- [ ] Fast indirect light: sky visibility is in; no light from emissive surfaces
      (idea, to be measured after the gate: a small share of the Radiance caches in fast mode)
- [x] Benchmark scene generator shared with Cycles
- [ ] Glass and clearcoat of imported materials are drawn (wrap modes and a transform per texture are)

Accepted when Fast mode holds 60 FPS at 1080p on the defined typical scene, direct lighting matches Cycles within limits
set beforehand, a broken shader edit keeps the old image and reports the error, and an unchanged paused scene uses almost no GPU.

## Stage 3: lighting proof (stops for the user)
- [x] Reference path tracer, validated by furnace tests and Cycles
- [x] Acceleration structures with dynamic updates; irradiance cache; screen probes; temporal filter
- [ ] Before the gate, from the independent review of the GI at ef15671:
  - [x] the variance of the temporal filter overflows in bright scenes, which switches the fast reaction off
  - [x] the live picture averages the transition in after a change of light, material or sky, and keeps a remainder
  - [x] the light itself took 14 to 58 frames to follow a switch; now 11 to 13, goal 15
  - [ ] light leaks through walls of 4 cm into single cells: in ten runs with different random numbers up to 0.17 % of
        the light outside, 3 above the limit of 0.1 % (1 of 10 before the faster reaction to switches; that may be chance). In full
        sun that is about 17 nits on average, 50 at most (calculated), so it shows in a closed dark room. The test warns above the limit and fails above 0.5 %. A first fix ends it in half of
        the runs only (2026-12-23)
  - [ ] foliage splits cells down to 6 cm at any distance and fills the table; refused cells are not reported
  - [x] lamps fall off differently in the cache than in direct light, so their bounce is too dark (`truth_test.cpp`)
  - [x] tests with limits on both sides: sealed room, lamp with a range, light switch on the live picture
- [x] Reflections connected to the renderer. Known limits: `radiance.md`
  - [ ] they lose 1 to 9 % of the light of lamps, by roughness and number: the filter judges neighbours only by a pixel's own noise, and
        rays are weighted wrongly; both corrections go in together, with a test against the exact value
- [x] Shadow rays of lamps only where the lamp shows
- [x] `resolution_scale`: 1 by default, never changed by the engine itself. MetalFX in motion, own accumulation at rest; the gate
      reports native and upscaled separately
  - [ ] open: drawn at half size with reflections, a still view stays 1.003 to 1.009 RMS (of 255) away from the native picture; the
        limit is 1 and stays (night room, 480x270). Causes: rays shared between neighbours (metal box too dark), and the choice between
        shadow rays and the GI's cells, which depends on the size of a drawn pixel (floor below it)
- [ ] After those: with 16 or more emitters false alarms make the cells noisier; dim emissive textures change colour; one changing light makes all cells noisy; changed materials and geometry are not passed on; emission
      above 65,408 nits is cut off; objects moving towards the camera lose their history; small bright emitters are blotchy
- [ ] Gate table measured before and after these fixes; each timing marked as quiet or disturbed by other memory traffic
- [ ] Side by side with Unreal 5.8 on this Mac (agreed by the user on 2026-12-23, for one session): same geometry, materials, lights
      and cameras; rows 4 and 7 of the gate table, stills by day, in the evening and at night, a camera path, speed and memory.
      No number counts before the calibration of the light values passes
- [ ] Two captures of the same view differ by noise that shows at night (44 % of the pixels by more than 3 of 255 in one process):
      less than 5 %, measured between captures with different random numbers
- [ ] First after the open candidate: lamps at night without blotches on ground and walls and without bright specks in windows. Beside
      Lumen this is the most visible weakness (village at night, 2026-12-23: Unreal's ground is smooth, ours is cloudy)
- [ ] Exposure at night that does not wash out what is near the lamps
- [ ] A sky that changes (sun in motion, later clouds) makes the renderer wait every frame for a copy on the CPU that the rays read;
      found by reading, to be measured. The rays must read the sky on the GPU
- [ ] The fast reaction to a changed light has one rest period for all lights: a sun that turns all the time, or a lamp that flickers,
      hides the switch of another lamp. One per light, with a test for both
- [ ] The time shown for the GPU leaves out what is prepared before the picture (the sky drawn anew): show it, and count it in benchmarks

Accepted against the fixed table in `radiance.md`.

## Finish requirement: the default look (requested by the user, 2026-12-22)
A new project must look as good as Unreal does out of the box, with no tuning by the user or the agent.
- [ ] Defaults for sun, sky and atmosphere, sky light, shadows, exposure, tone mapping, bloom, antialiasing, materials and
      `radiance` quality that work together indoors, outdoors, by day and at night. `aether` starts new scenes with them.
- [ ] Compared with Unreal's default level and default settings, using the same geometry, materials and camera, side by side
      in stills and motion. Unreal sessions need the user's agreement first.
- [ ] A finished showcase scene built through MCP, delivered as images and a video under 20 seconds, with measured FPS.

Target values, sources and the gap table: `docs/research/default-look.md`. Order: automatic exposure as the camera default,
consistent sun and sky values and a default scene; ACES-based tone curve; bloom, then local exposure; height fog and aerial
perspective; environment maps and clouds; vignette, motion blur, upscaling. Done up to local exposure, and the default scene.

Defaults are part of the engine and are tested: `render.default_look` holds nine stored pictures against new ones. Missing: the
village at night in radiance mode. One of them stores a known fault, see the header of `default_look_test.cpp`.

- [ ] Sky with the sun between 0 and 10 degrees: at most 15 % error against the photon simulation (now 28 to 53 % at 2 degrees)
- [ ] A new project beside Unreal's (pictures of 2026-12-23): theirs has clouds and a tiled floor, ours looks bare. First a tiled
      floor in `scene.new` (own design, 1 m tiles, no shimmer far away), then clouds as the first item after the gate
- [ ] After the Stage 3 gate, in this order: a thin high cloud layer, environment maps, a spike for volumetric clouds that stops above
      1 ms (`default-look.md`, 6.4); an own upscaler that keeps thin lines, as the path for systems without MetalFX

## Later stages
4 full Radiance: reflections in motion, denoising, invalidation,
optimization, upscaling; many lamps: the cost of their shadows grows with their number (64 at night: about 90 ms, disturbed
measurement), so a fixed number of shadow rays per pixel spent on the lamps that matter (reservoir sampling, as published in
ReSTIR, 2020) and lamps found through a clustered grid. 5 Jolt, ozz, Luau, audio, navigation, multi-agent
conflicts. 6 Preview, Player packaging, village demo. 7 DX12, WebGPU, Vulkan. Detailed when the previous stage closes.
