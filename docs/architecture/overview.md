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
| `player` | shipped runtime | everything except nexus server, mcp, cli, preview |

Two rules enforced by the build:
1. `player` does not link `nexus`, so development commands cannot ship by accident.
2. Only `rhi` backends and the macOS platform layer may include Apple headers.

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
- When paused and unchanged, the engine stops rendering. `radiance` first runs until its history converges.

## Render modes

`render.mode` is `fast` or `radiance` and switches at runtime. Both read the same `RenderScene`, materials and G-buffer.

| | fast | radiance |
|---|---|---|
| Direct light, shadows, sky, post | shared | shared |
| Diffuse indirect | sky ambient, dimmed by a traced estimate of how open a place is to the sky (`shaders/openness.slang`) and by ambient occlusion; bounce light is **pending** | dynamic GI (`engine/radiance/realtime`) |
| Reflections | sky only; screen space is **pending** | sky only for smooth surfaces; ray traced is **pending** |
| Caches of GI | freed with the first fast frame | resident |
| Acceleration structures (`engine/radiance/rt_scene`) | created for ray-traced shadows and the openness estimate. Without ray queries: shadow maps, and a sky ambient that ignores walls | the same ones |

Imported models are drawn at full detail only; their LODs and meshlets are not used yet. Each submesh is drawn with its own
material, unless the entity or its `MeshRenderer.material` names one for all of it. Textures are uploaded over several
frames: a window shows the material's constants until they arrive, a capture waits for them. Rays (shadows of masked
surfaces, GI) read base colour, alpha, surface and emissive textures, but no normal or occlusion maps.

The engine never changes mode by itself. If radiance is unsupported, the request fails with `capability_missing`.
Each capture stores mode, resolutions, settings hash and accumulated frame count.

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
