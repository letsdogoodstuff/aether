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
- [ ] RHI interface and Metal backend: device, buffers, textures, pipelines, barriers, timers, offscreen target, readback
- [ ] Shader build, reflection, conformance tests
- [x] Nexus: registry, batch, transactions, socket server, generated schemas, crash recovery (review pending)
- [x] CLI and MCP bridge that survives engine restarts (review pending)
- [ ] Minimal lit renderer, capture command, headless and SDL3 window modes

Accepted when the six checks in `command-api.md` pass, sanitizer runs are clean, a scene is built and captured through
MCP by the lead, and size, startup and idle use are recorded. Deliver images and a video.

## Stage 2: raster base and Fast mode
- [ ] Render graph with aliasing; G-buffer with motion vectors; PBR materials with a baked hit material
- [ ] Sun cascades, local shadows, sky, ambient occlusion, HDR, exposure, tone mapping, temporal antialiasing
- [ ] glTF and texture import, asset registry, file watching, shader hot reload
- [ ] Fast indirect light, chosen by a cost test
- [ ] Benchmark scene generator shared with Cycles and Unreal

Accepted when Fast mode holds 60 FPS at 1080p on the defined typical scene, direct lighting matches Cycles within limits
set beforehand, a broken shader edit keeps the old image and reports the error, and an unchanged paused scene uses almost no GPU.

## Stage 3: lighting proof (stops for the user)
- [ ] Reference path tracer, validated by furnace tests and Cycles
- [ ] Acceleration structures with dynamic updates; irradiance cache; screen probes; world cache; temporal filter
- [ ] Optional, does not block the gate: Lumen reference capture (ask the user first)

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
perspective; environment maps and clouds; vignette, motion blur, upscaling.

Defaults are part of the engine and are tested: a stored image set fails the build when the default look changes unintentionally.

## Later stages
4 full Radiance: reflections, denoising, invalidation, optimization. 5 Jolt, ozz, Luau, audio, navigation, multi-agent
conflicts. 6 Preview, Player packaging, village demo. 7 DX12, WebGPU, Vulkan. Detailed when the previous stage closes.
