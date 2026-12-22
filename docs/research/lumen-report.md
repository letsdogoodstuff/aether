# Lumen research report: basis for Aether Radiance

Date: 2026-12-22. Status: research input for design, not a design decision.
Target: Mac mini M4, 10-core GPU, 16 GB, macOS 26; 60 FPS at 1080p output, about 720p internal.

**How to read the labels.** Facts with a link are *sourced*. **[M]** is *measured* on this Mac (Appendix A).
**[E]** is an *estimate* with its basis given. **[U]** is something I could not verify.
All DX12 statements about Aether are unvalidated until run on Windows hardware.

## 0. Conclusions

1. **The approach is viable at 720p internal, but tight.** My estimate for all of Radiance is about 8.4 ms [E], plausible
   range 5.9-11.7 ms. Native 1080p at 60 FPS is unlikely (2.25x the pixels).
2. **Keep** screen traces then hardware rays, octahedral screen probes, a world radiance cache, probe reuse for rough
   specular, our own denoising, and no distance fields.
3. **Change the surface cache.** Start with a world-space hashed *irradiance* cache plus real albedo fetched at the hit.
   Keep mesh cards as the fallback. Cards solve a problem (hits with no attributes) that hardware triangle hits do not have.
4. **Rays are not the main bottleneck on M4; full-screen passes, memory bandwidth and geometry working set are.**
   Incoherent diffuse rays ran at 280-670 Mrays/s [M], before any hit shading.
5. **MetalFX's denoising upscaler does not fit 60 FPS here:** 8.6-11.0 ms at 720p to 1080p [M]. The plain temporal
   scaler costs about 1.7-1.8 ms [M].

## 1. Reference numbers

### 1.1 Lumen on PS5, 1080p internal ([L22])

| Scene | High, 60 FPS target: cache / gather / reflections / total | Epic, 30 FPS target: total |
|---|---|---|
| Land of Nanite (software RT) | 0.47 / 2.07 / 0.23 / **2.77 ms** | 4.63 ms |
| Lyra (software RT) | 0.36 / 1.65 / 2.28 / **4.29 ms** | 8.70 ms |
| Matrix Awakens (hardware RT + far field) | 1.03 / 3.05 / 2.30 / **6.38 ms** | 11.31 ms |

High uses 1/16 ray per pixel (rpp) for the gather and 1/4 rpp for reflections; Epic uses 1/4 and 1 ([L22]).
Epic's current guide gives 4 ms (60 FPS) and 8 ms (30 FPS) console budgets at 1080p ([PERF]).

Final gather detail, PS5, 1080p, 1/2 rpp ([L21]):

| Pass | ms | Pass | ms |
|---|---|---|---|
| World radiance cache | 0.53 | Probe-space filter | 0.24 |
| Place probes | 0.13 | Interpolate and integrate | 0.62 |
| Generate rays | 0.35 | Screen bent normal | 0.39 |
| Trace | 1.07 | Temporal filter | 0.32 |
| | | **Total as published** (rows sum to 3.65) | **3.74** |

At 1/8 rpp with the bent normal off, the total was 2.15 ms ([L21]).

### 1.2 Scaling PS5 to M4 at 720p [E]

- Pixels: 0.444x. Bandwidth: PS5 448 GB/s ([PS5]) against M4 120 GB/s ([MINI]), so 3.7x less.
- Compute: PS5 10.3 TFLOPS ([PS5]) against roughly 4.3 for M4 [U] (Apple does not publish it), so about 2.4x less.
- Combined: a screen-space pass on M4 at 720p should cost about **1.06x (ALU-bound) to 1.66x (bandwidth-bound)** its PS5
  1080p time. Lumen High's 4.29-6.38 ms maps to about 4.5-10.6 ms.
- Limits: this ignores architecture differences, console-specific tuning and async compute.

### 1.3 Ray throughput on this M4 [M]

1280x720 dispatch, opaque triangles, random hemisphere rays, no hit shading. Rates count only valid rays.

| Scene | Diffuse, long | Diffuse, 2 m | Any-hit, long | Glossy | TLAS build |
|---|---|---|---|---|---|
| 500 instances, 4 meshes | 672 Mrays/s | 906 | 892 | 877 | 0.12 ms |
| 5,000 instances, moderate overlap, 4 meshes | 613 | 786 | 838 | 918 | 0.36 ms |
| 5,000 instances, heavy overlap, 4 meshes | 518 | 633 | 736 | 867 | 0.39 ms |
| 30,000 small instances, 4 meshes | 556 | 720 | 701 | 863 | 0.70 ms |
| 5,000 instances, moderate overlap, **300 unique 20k-triangle meshes** | **281** | **462** | **531** | **829** | 0.37 ms |

- Same instances, more unique geometry: diffuse throughput halves. BVH working set matters more than instance count here.
- `intersector` and `intersection_query` were within about 2% of each other for opaque triangles.
- BLAS size: about 110 bytes per triangle before compaction.
- Independent check: a third party reports about 650 Mrays/s on a base M4 through D3DMetal, 80,000 triangles ([ALLOY]).
- These are upper bounds. Real scenes add material fetches, larger working sets and contention.

## 2. Subsystems

Each section covers the same nine points in compact form.

### 2.1 Scene representation

- **Problem:** rays need geometry, material and lighting off screen, at a cost independent of raster detail.
- **Published:** Lumen traces simplified Nanite fallback meshes, or ray tracing proxies ([TECH]). Matrix Awakens culled
  1.5 M loaded instances to about 100 K, with detailed meshes inside 150 m ([OW22]). Merged far-field geometry cost
  2.63 ms against 2.43 ms near-only and 3.47 ms brute force ([OW22]). AC Shadows runs about 2,000 BLAS, 30,000 TLAS
  instances and 320 MB on Xbox Series X ([ACS]). GIBS drops alpha-tested geometry and uses one albedo per mesh-material ([GIBS2]).
- **Alternatives:** full-detail BVH; voxels; distance fields (2.2).
- **Metal:** instance acceleration structure plus bindless argument buffers (tier 2, Apple6 and later, [MFST]).
- **DX12:** TLAS plus descriptor-heap bindless.
- **Fit:** good; keep one `RtScene` with instance, geometry and material tables indexed by hit IDs.
- **Performance:** unique-triangle budget first (1.3), overlap second.
- **Risks:** proxy and raster mismatch causes self-shadowing; Epic states culling faces does not fully fix it and adds about 10% ([ML25]).
- **Validate:** RT-primary versus G-buffer depth and normal difference view; traversal heat map per asset.

### 2.2 Mesh and global distance fields

- **Problem:** software tracing without RT hardware, and merging overlapping instances.
- **Published:** 8^3 bricks, narrow band of 4 voxels, 320 MB fixed mesh pool; global field of 4 clipmaps at 256^3; detail
  traces limited to 2 m ([L22]). Walls should be at least 10 cm thick to avoid leaks ([TECH]). In a scene with about 100
  overlapping meshes per point, gather tracing was 0.94 ms (global SDF) against 10.03 ms (hardware) ([L22]).
- **Trend:** Epic now recommends hardware RT as the console default ([PERF]). A secondary source reports that mesh SDF detail
  traces are deprecated as of 5.7 ([LOO57]); not confirmed in a primary source [U].
- **Alternatives:** overlap linting, merged proxies, short rays that fall back to a cache.
- **Metal / DX12:** plain compute and 3D textures on both.
- **Fit:** the only route to WebGPU without RT, which is a Stage 7 question.
- **Performance:** adds update cost and hundreds of MB on a 16 GB shared-memory machine.
- **Risks of skipping:** kitbashed content could sink us.
- **Validate:** a "100 overlapping meshes" stress scene. **Decision: skip. Revisit only if that scene fails after proxy merging.**

### 2.3 Surface cache and mesh cards

- **Problem:** cheap lighting and material at ray hits, and the storage for multi-bounce.
- **Published (cards, [L22]):** placed at import; 128x128 pages in a 4096x4096 atlas; material layers total 88 MB
  (16+8+32+16+16); capture budget 512x512 texels per frame; lighting budget 1024x1024 texels direct and 512x512 indirect;
  up to 8 lights per 8x8 tile. Default 12 cards per mesh ([TECH]).
- **Why cards exist:** SDF hits have no UVs or attributes ([L22]). Epic keeps them for hardware RT as a fast path: Matrix
  reflections cost 2.44 ms with the cache and 11.54 ms with full hit lighting, due to very complex materials ([L22]).
- **Published weaknesses:** uncovered areas are black in reflections; interiors need walls, floors and ceilings as
  separate meshes; skinned meshes get only six cards ([TECH]).
- **Alternative: world-space hash cache.**
  - id Tech 8: 25 cm cells with LOD, 14 MB, about 20,000 entries shaded per frame, shipping at 60 Hz or more ([ID8]).
  - SHaRC: 40 bytes per entry, 160 MiB at 2^22 entries, updated from about 4% of paths ([SHARC]).
  - GI-1.0: cells keyed on position and direction, with explicit handling for leaks and cell noise ([GI1]).
  - Kajiya: 12 clipmaps of 32^3, up to 65,536 entries, about 0.55 ms on an RX 6800 XT ([KAJ]).
- **Other alternatives:** surfels ([SURF21], [GIBS2]); per-probe G-buffers (55 MB for 10,240 probes, [ACS]).
- **Recommendation:** hash cache storing *demodulated* irradiance. At a hit, fetch albedo and emissive from the real
  textures at a ray-cone mip, multiply by cached irradiance. Reflections keep texture detail while lighting stays cheap.
- **Metal:** triangle and instance ID from the hit; full 64-bit atomics on Apple9 ([MFST]) allow single-word key inserts.
- **DX12:** same; use 64-bit atomics where available, otherwise a 32-bit checksum scheme.
- **Fit:** pure compute, no raster capture pass, no import step, works on skinned meshes.
- **Performance:** about 0.9 ms [E] (section 4). Memory about 48 MB at 2^20 entries of 48 bytes [E].
- **Risks:** leaks through thin walls, blocky lighting and soft shadow edges in mirrors, hash thrash under fast motion.
  Requires our material system to expose a cheap "hit material" (albedo, emissive, roughness).
- **Validate:** thin-wall sun test, mirror texture test, occupancy and eviction counters, A/B against path-traced hits.

### 2.4 Screen tracing

- **Problem:** hide mismatch between raster and RT geometry; add fine contact detail and geometry missing from the BVH.
- **Published:** hierarchical-Z walk; half resolution for diffuse rays; hand off by stepping back to the last unoccluded
  position; compacting rays afterwards sped later tracing by up to 50%; order-preserving compaction gave 21% faster reflection
  tracing ([L22]). MegaLights uses at most 50 iterations, thin assumed thickness and limited length ([ML25]).
- **Alternatives:** ray bias only; a short first ray ignoring back faces, then a long ray ([L22]). Epic combines both.
- **Metal:** compute over an HZB mip chain; SIMD reductions exist from Apple7 ([MFST]). **DX12:** wave intrinsics.
- **Fit:** good. Wave size differs per vendor, so compaction must not assume one.
- **Performance:** about 0.35 ms for probe rays [E]; Epic calls it a small net win with hardware RT ([L22]).
- **Risks:** view-dependent GI; "the more they do, the more you notice when they fail" ([L22]).
- **Validate:** toggle on/off and measure energy change; pan so an occluder leaves the screen and measure the jump.

### 2.5 Hardware and software ray tracing

- **Problem:** exact intersection at incoherent-ray cost.
- **Published:** Lumen's fast path forces opaque geometry, avoids any-hit shaders and shrinks the payload from 64 to 20 bytes
  ([L22]). Inline tracing saved 0.5 ms on average on Xbox ([OW22]). GIBS caps ray length near 20 m with a probe
  fallback and cut surfel time by about 60% ([GIBS2]).
- **Metal:** Apple advises `intersector` over the query API, opaque triangles, minimal payloads and few custom
  intersection functions ([A111375], [A111374]). My opaque-only test showed no difference [M], so Apple's advice mainly
  matters once alpha-tested functions are used.
- **DX12:** DXR 1.1 `RayQuery` with indirect dispatch. DXR 1.2 adds opacity micromaps and shader execution reordering ([DXR12]).
- **Fit:** expose one portable operation: an opaque inline ray in compute. Treat reordering and micromaps as optional.
- **Performance:** plan on 200 Mrays/s long diffuse, 300 short, 350 shadow, 400 glossy [E]: the worst row in 1.3 reduced
  by about 30-50% for hit work and contention.
- **Risks:** foliage. Start with opaque-only, then stochastic or cached opacity.
- **Validate:** the Appendix A probe, rerun with the real scene.

### 2.6 Screen probe gather

- **Problem:** about 0.5 rpp is affordable while indoor quality needs hundreds of samples ([L21]).
- **Published ([L21]):** one probe per 16x16 pixels; hierarchical refinement to 8 and 4 pixels; 8x8 octahedral map (64 rays) in
  world-space directions; adaptive probes appended at the atlas bottom with a hard cap; jittered placement. Rays are guided
  by BRDF times last frame's radiance; three low-value rays are culled for each supersampled direction, and only the BRDF
  may cull. A 3x3 probe filter matches a 48x48 pixel filter; neighbour hits are rejected by angle error, with neighbour hit
  distance clamped to keep contact shadows.
- **Alternatives:**
  - ReSTIR GI: 8.9 ms on an RTX 3090 at 1080p; 48 bytes per reservoir ([RGI]). Five reservoirs per pixel is about 220 MB at 720p [E].
    MegaLights rejected ReSTIR for consoles over constant cost, extra rays and correlated samples that hurt denoisers ([ML25]).
  - GI-1.0: one probe per 8x8 tile spread over frames, 1/4 rpp, 1.93-3.12 ms on an RX 6900 XT ([GI1]).
  - id Tech 8: 1 ray per pixel at half or quarter resolution, zero shading, stored as 2-band SH ([ID8]).
  - DDGI and Lumen Lite: see 2.7.
- **Metal / DX12:** compute only. **Fit:** excellent.
- **Performance:** 3.95 ms with integration, AO and temporal [E], section 4.
- **Risks:** blotchy low-frequency noise, probe-grid patterns, thin objects without probes.
- **Validate:** raise rays and density and confirm convergence to our path tracer. Epic used exactly this check ([L21]).

### 2.7 World radiance cache

- **Problem:** small distant bright features (a window across a room) cause noise and long expensive rays.
- **Published ([L21], [L22]):** sparse probes in camera-centred clipmaps; 32x32 radiance per probe, up to 64x64 effective near the
  camera; screen rays shortened to about 2 m, then interpolate; sphere parallax correction prevents leaks; probe rays skip the
  interpolation footprint; persistent allocation with a fixed update count from a GPU priority queue.
  Too small an update budget causes lighting pops ([PERF]).
- **Alternatives:** DDGI: 8x8 irradiance and 16x16 depth per probe; 2.6 ms on an RTX 2080 Ti with 64 rays per probe ([DDGI]).
  GIBS: 3 clipmaps, about 100 K probes, 6 K updated per frame, under 100 MB ([GIBS2]).
- **Lumen Lite:** Epic's Medium tier swaps the gather for irradiance fields ([PERF]). Reported as twice the speed of High, but
  I could only read this through search summaries of the 5.8 notes [U].
- **Metal / DX12:** 3D indirection texture plus a 2D atlas. **Fit:** excellent.
- **Performance:** 96 probes x 1,024 rays = 98,304 rays, about 0.5 ms plus 0.2 ms management [E].
  Memory about 38 MB for 4,096 probes at 34x34 and 8 bytes [E].
- **Risks:** leaks between rooms, pops on fast turns, hitches without a fixed budget.
- **Validate:** "small distant window" room, noise with the cache on and off; 180-degree snap turn.

### 2.8 Final gather and integration

- **Problem:** turn low-resolution radiance into full-resolution, normal-mapped irradiance.
- **Published ([L21]):** convert probe radiance to third-order SH, load it coherently per pixel; plane-weighted, jittered interpolation;
  full-resolution bent normal with a reach of about 16 pixels restores contact shadows. A later improvement applies that short-range
  occlusion after the temporal filter so it does not lag ([L22]). Half-resolution integration saves about 0.5 ms on
  console at the cost of softer normals ([LOO57], secondary).
- **Alternatives:** per-pixel BRDF sampling of probes (noisier, incoherent, [L21]); 2-band SH ([ID8]).
- **Metal:** prefer 16-bit math and compact formats. **DX12:** 16-bit types where supported.
- **Fit:** good. **Performance:** the largest non-trace cost: 0.8 ms plus 0.5 ms AO [E].
- **Risks:** bandwidth; SH ringing near strong lights.
- **Validate:** normal-mapped wall and stacked-objects contact test against the path tracer.

### 2.9 Multi-bounce

- **Problem:** interiors are too dark with one bounce.
- **Published:** Lumen gathers in surface-cache space from last frame's result: 4x4 hemispherical probe per 4x4 texel tile, 4-frame
  accumulation, under 1/16 of Lumen's budget ([L22]). Kajiya feeds its irradiance cache into itself ([KAJ]). GI-1.0's bounce
  reuse only works when the reflector was visible last frame ([GI1]).
- **Alternatives:** longer paths in some pixels (25% in [RGI]).
- **Recommendation:** each updated cache cell traces a few hemisphere rays and reads the cache at their hits. No dependence on the screen.
- **Metal / DX12:** same compute kernel. **Fit:** excellent.
- **Performance:** 16,384 cells x 4 rays = 65,536 rays, about 0.33 ms [E].
- **Risks:** energy gain from biased feedback, which can run away in white rooms; slow convergence.
- **Validate:** closed white furnace test (energy must stay bounded) and bounce-by-bounce comparison.

### 2.10 Reflections

- **Problem:** sharp and glossy specular including off-screen content.
- **Published ([L22]):** sample the visible GGX lobe, trace, spatial reuse, temporal accumulation, bilateral cleanup, all on tiles.
  Roughness above 0.4 reuses screen probes and saves 50-70%. Roughness 0.3-0.4 shortens rays into the world cache and saved a
  further 16% on road reflections. The current guide keeps 0.4 as default and offers one ray per two pixels ([PERF]).
- **Alternatives:** Kajiya: half-resolution rays with temporal reservoirs, about 2.2 ms on an RX 6800 XT ([KAJ]). AC Shadows:
  half resolution, 3.77 ms on PS5 Pro at 1440p ([ACS]). id Tech 8 disabled RT reflections on consoles ([ID8]).
- **Metal / DX12:** indirect tile dispatch on both. **Fit:** good.
- **Performance:** 40% screen coverage x 1/2 rate = 184,320 rays; 1.8 ms with denoising [E]. Highly content-dependent.
- **Risks:** a visible seam at the roughness threshold; cache-resolution shadows in mirrors.
- **Validate:** roughness ramp from 0 to 1, checked for a discontinuity; mirror room.
- **Aether choice:** for roughness below about 0.1, add one sun shadow ray at the hit.

### 2.11 Temporal accumulation

- **Problem:** hide probe jitter and reach enough effective samples.
- **Published:** Lumen rejects by depth and normal instead of neighbourhood clamping: stable, but slow to react. It speeds up when
  probe rays hit fast-moving objects ([L21], [L22]). Call of Duty argues variance clamping is not good enough and uses temporal
  gradients at 8x8 resolution to reset history and redirect rays under a fixed ray budget ([COD26]).
- **Alternatives:** clamping (MegaLights uses 5x5 variance clipping, [ML25]); recurrent blur.
- **Recommendation:** depth and normal rejection first, then add temporal gradients from cached-ray re-tests as a Stage 4 upgrade.
- **Metal / DX12:** compute; keep history formats small. **Fit:** excellent.
- **Performance:** 0.45 ms diffuse [E].
- **Risks:** ghosting behind characters; denoiser history at internal resolution blurs detail before upscaling ([ML25]).
- **Validate:** light switch, moving door, running character: frames to 90% of the converged value.

### 2.12 Spatial filtering and denoising

- **Problem:** remaining variance, especially after disocclusion.
- **Published:** filter radiance in probe space, cheaply, rather than in screen space ([L21]). Reflections use a bilateral filter only
  where variance is high, doubled on disocclusion, with tonemapped weights ([L22]). MegaLights uses one sparse rotated kernel,
  as multiple a-trous passes were too expensive: 0.96 ms on PS5 ([ML25]).
- **Alternatives:** NRD: 2.55 ms for diffuse plus specular on an RTX 4080 at 1440p ([NRD]), so not viable on M4.
  MetalFX denoised scaler: 8.6-11.0 ms for 720p input, 21.1-22.6 ms for 1080p input (medians) [M]. It needs noise-free normals, albedo,
  specular albedo and roughness ([A211]), and Apple9 or later ([MFST]).
- **Metal / DX12:** own compute filters on both, so results match. Vendor denoisers can be optional quality modes.
- **Fit:** own filters win on portability and cost.
- **Performance:** included in each pass. **Risks:** over-blur and lost contact detail.
- **Validate:** error after 1, 4, 16 and 64 frames; use the MetalFX denoiser as an offline quality comparison.

### 2.13 Acceleration structures

- **Problem:** keep the BVH current for moving content.
- **Published:** UE rebuilds the TLAS each frame: about 2 ms at 100 K instances, 0.3 ms effective on the async queue; BLAS work is
  budgeted in triangles, and skinned meshes use aggressive LODs ([OW22]). Compaction cut BLAS memory from 1,218 to 723 MB ([OW22]).
  Mixing near and far geometry in one TLAS cost near rays 44%; separate structures avoid it ([L22], [OW22]).
- **Metal:** refit, compaction, and "prefer fast intersection" or "minimize memory" options ([A211]).
- **DX12:** equivalent build flags, update and compaction. **Fit:** good.
- **Performance:** TLAS 0.36-0.70 ms for 5,000-30,000 instances; 20,000-triangle BLAS about 0.6 ms each [M].
- **Risks:** build spikes when streaming. Apple warns about stacked instances in one spot ([A111374]).
- **Validate:** 50 skinned characters, plus a streaming burst; assert per-frame triangle budget.

### 2.14 Cache invalidation

- **Problem:** stale light after doors, destruction or light changes.
- **Published:** Lumen prioritises by last use minus last update with a fixed budget ([L22]). DDGI variants lower history weight when a
  probe texel changes by more than 25% and drop it to zero above 80% ([DDGI2]). Kajiya re-tests stored samples every third frame ([KAJ]).
- **Recommendation:** three signals: (a) scene events mark world regions dirty, (b) re-traced samples detect change, (c) age-based refresh.
- **Metal / DX12:** GPU histogram plus indirect dispatch. **Fit:** excellent.
- **Performance:** fixed by design; latency varies instead. **Risks:** dirty storms from the sun moving.
- **Validate:** sun sweep, light toggle and wall removal; report time to 90%.

### 2.15 GPU memory [E unless linked]

| Item | Estimate | Basis |
|---|---|---|
| BLAS, 3 M unique triangles | 200-330 MB | 110 bytes per triangle [M]; lower bound assumes the 41% compaction seen in [OW22] |
| Hash irradiance cache | 48 MB | 2^20 x 48 bytes |
| World radiance cache | 38 MB | 4,096 x 34x34 x 8 bytes |
| Screen probes, SH, guiding | 15 MB | 4,500 probes with history |
| 720p history and scratch | 75 MB | about 10 RGBA16F targets at 7.4 MB |
| TLAS and tables | 15 MB | 6.4 MB for 30,000 instances [M] |
| **Total** | **about 390-520 MB** | GIBS fits 500 MB on Xbox Series S including RT resources ([GIBS2]) |

- **Problem:** GPU memory is shared with the CPU and OS on a 16 GB machine.
- **Metal:** private and aliased heaps, residency sets. **DX12:** placed resources with aliasing.
- **Fit:** the render graph should own aliasing. **Alternative:** cards add 88 MB before lighting layers ([L22]).
- **Risks:** SHaRC-sized defaults (160 MiB) are too generous here. **Validate:** per-system counters with a hard cap in tests.

### 2.16 Scalability

- **Problem:** one content set across very different GPUs.
- **Published:** each Lumen level costs about half the one above ([PERF]). Rays, probe spacing and reflection rate are the main levers ([L22], [PERF]).
- **Proposed tiers:**
  - *Quality:* 16 px probes, adaptive cap 50%, reflections at 1 rpp. 30 FPS on M4.
  - *Standard:* section 4.
  - *Reduced:* 24 px probes (about 130,000 rays, the same count as Lumen High at 1080p), half-resolution integration.
  - *Lite:* world irradiance field only, plus AO and screen-space reflections.
- **Metal / DX12:** same parameters. **Fit:** excellent. **Performance:** see section 4.
- **Risks:** tiers drifting in overall brightness. **Validate:** mean luminance within 3% between tiers. Never switch tiers silently (project rule 6).

## 3. Algorithm comparison

| Algorithm | Published cost | Strengths | Weaknesses | Role for Aether |
|---|---|---|---|---|
| Lumen screen probes | 2.15-3.74 ms, PS5 1080p ([L21]) | Good indoors; low ray count | Complex; temporal lag | **Core** |
| GI-1.0 | 1.93-3.12 ms, RX 6900 XT 1080p ([GI1]) | No scene preprocessing; hash cache; open code | Bounces depend on last frame's view | **Main open reference** |
| DDGI | 2.6 ms, RTX 2080 Ti ([DDGI]) | Simple, stable | Flat look, leaks, slow updates ([L21]) | Lite tier |
| ReSTIR GI | 8.9 ms, RTX 3090 1080p ([RGI]) | Large error reduction | Memory, extra rays, correlation | Rejected on M4 |
| Surfel GI (GIBS) | 2.5 ms, Xbox Series X 1440p ([GIBS2]) | Shipped at 60 Hz | Spawning gaps; more than 50 dispatches | Rejected; borrow ray capping |
| id Tech 8 GI | No total given ([ID8]) | Very simple; ships at 60 Hz or more | Softer detail | **Fallback design** |
| AC Shadows | Diffuse: 3.75 ms, or 4.98 ms on the async queue (my reading of the table), Xbox Series X 1440p ([ACS]) | Robust open world | 30 FPS quality mode | Reference only |
| Kajiya | 8.4 ms whole frame, RX 6800 XT 1080p ([KAJ]) | Close to path tracing | Unmaintained; ReSTIR cost | Ideas for cache and validation |
| LuxGI | None published ([LUX]) | Lumen-like SDF plus DDGI demo | No licence | Read documentation only |
| SHaRC | 160 MiB at 2^22 ([SHARC]) | Easy hit cache | NVIDIA licence | Concept only |

## 4. Recommended Radiance pipeline (Standard tier, 1280x720 internal)

All budgets are **estimates [E]**. "x PS5" is the published PS5 1080p time multiplied by 1.06-1.66 (section 1.2).
Ray times use the planning rates in 2.5.

| # | Pass | Work | Budget | Basis |
|---|---|---|---|---|
| 1 | TLAS rebuild, skinned refit | up to 10,000 instances | 0.70 ms | TLAS 0.36-0.70 [M]; refit is a guess |
| 2 | HZB, tile classification | closest-depth mips | 0.30 ms | guess |
| 3 | Irradiance cache update | 65,536 shadow rays + 65,536 bounce rays | 0.90 ms | 0.19 + 0.33 rays, about 0.4 shading and hashing |
| 4 | World radiance cache | 96 probes x 32x32 | 0.70 ms | 0.49 rays + 0.2 management |
| 5 | Probe placement, ray guiding | 3,600 + up to 900 adaptive probes | 0.60 ms | 0.48 x PS5 = 0.51-0.80 |
| 6 | Probe traces | 288,000 rays: screen, then hardware to 2 m | 1.30 ms | 0.96 rays + 0.35 screen |
| 7 | Probe filter, SH | 3x3 in probe space | 0.30 ms | 0.24 x PS5 = 0.25-0.40 |
| 8 | Integration | full internal resolution | 0.80 ms | 0.62 x PS5 = 0.66-1.03 |
| 9 | Short-range AO | about 16 px reach, no history | 0.50 ms | 0.39 x PS5 = 0.41-0.65 |
| 10 | Diffuse temporal | depth and normal rejection | 0.45 ms | 0.32 x PS5 = 0.34-0.53 |
| 11 | Reflections | 184,320 rays, roughness < 0.4 | 1.80 ms | 0.46 rays + 0.4 hits + 0.9 denoise |
| | **Radiance total** | | **8.35 ms** | range 5.9-11.7 (-30% / +40%) |
| 12 | MetalFX temporal scaler to 1080p | | 1.80 ms | 1.73-1.79 [M] |
| | **Left for everything else** | | **6.52 ms** | 16.67 - 8.35 - 1.80 |

"Everything else" is G-buffer, sun and local shadows, direct light, translucency, post and UI. That is tight, so plan for at
least 1 ms of slack. Levers, in order: 24 px probes; half-resolution integration; world cache updates every second frame;
reflections at 1/4 rate; lower internal resolution.

**Data flow.** Passes 3 and 4 read the previous frame's caches. Pass 6 reads the irradiance cache at hits and the world cache at 2 m
misses. Pass 11 does the same, and takes screen probes for rough surfaces. Sky light is the final miss.

**Portable rules.** Compute-only GI passes; opaque inline rays; indirect dispatch between trace stages; no assumed wave width;
every pass has a fixed work budget.

## 5. Where Aether should differ from Lumen

1. **Hashed irradiance plus real hit albedo, instead of mesh cards.** We only target hardware RT and control our material system.
   This removes import-time cards, missing-coverage failures and capture passes. Evidence: [ID8], [GI1], [GIBS2]. Counter-evidence:
   Epic still ships cards with hardware RT ([TECH]), so keep the lookup behind one interface: `position, normal, instance -> irradiance`.
2. **No distance fields.** Replace them with an overlap linter, merged proxies and short rays.
3. **Budget unique BVH triangles, not just instances** (1.3).
4. **History control by temporal gradients** ([COD26]) instead of only the fast-moving-hit heuristic.
5. **An irradiance-field Lite tier from the start.** It shares the world cache and is the fallback if screen probes miss budget.
6. **Reference path tracer as ground truth.** Matching Lumen's *bias* is not the goal. Compare to Lumen for look and to path tracing for correctness.

## 6. Top 10 visual parity failures

| # | Failure | Likely cause | Detection |
|---|---|---|---|
| 1 | Light leaks through thin walls | Hash cells or world probes spanning a wall | Sealed dark room under full sun; interior luminance must stay near zero |
| 2 | Interiors too dark or too bright | Missing bounces or feedback gain | Mean luminance against path tracer; white furnace test |
| 3 | Boiling, low-frequency blotches | Too few rays, poor guiding | Static camera: per-pixel temporal variance after low-pass filter |
| 4 | Ghosting behind movers | History kept too long | Scripted runner; compare with converged frame along the trail |
| 5 | Slow reaction to light changes | Cache budgets | Light toggle: frames to 90% |
| 6 | Lost contact shadows | Downsampled gather | Stacked-object scene; error in a band near contacts |
| 7 | Noise after disocclusion | No history | Orbit camera; error in pixels with history under 4 frames |
| 8 | Wrong or blurry off-screen reflections | Cache resolution, proxy mismatch | Mirror room against path tracer; texture sharpness metric |
| 9 | Pop when objects leave the screen | Screen trace and BVH disagree | Slow pan; per-frame luminance step |
| 10 | Seam at roughness threshold, or specular shimmer | Switch from rays to probes | Roughness ramp; gradient discontinuity at 0.4 |

For captures from the installed Unreal editor on this Mac, note that Epic lists Lumen hardware RT on macOS as *experimental*
(M2 and later) ([UEMAC]). Record which tracing mode produced each reference image. Running Unreal needs the user's approval.

## 7. Smallest Stage 3 experiment

**Question:** can screen probes plus a hashed irradiance cache reach acceptable indoor GI within budget on this M4?

- **Scene:** one two-room interior, about 1 M unique triangles, a small distant window, one door, one emissive panel, a mirror, a roughness
  ramp and one moving object. Add an "overlap" variant with 100 stacked meshes and a sealed-room variant.
- **Build only:** G-buffer, TLAS, sun with one shadow ray, irradiance cache with one feedback bounce, 16 px probes with BRDF and last-frame
  guiding, probe filter, SH integration, depth and normal temporal filter, and a reference path tracer.
- **Leave out:** reflections (except debug mirror rays), adaptive probes, AO, volumetrics, upscaling.
- **Step 2, same week:** toggle the world radiance cache on the distant-window room.

| Criterion | Pass | Rethink |
|---|---|---|
| GI passes at 720p, median of 300 frames | 5.5 ms or less | over 8 ms |
| Ray rate with cache lookup in the real scene | 200 Mrays/s or more | under 120 |
| Mean indirect luminance against path tracer | within 10% | over 25% off |
| Sealed-room leak | under 1% of outdoor luminance | visible leak |
| Light toggle to 90% | 15 frames or fewer | over 45 |

- **If only the hash cache fails:** swap in cards behind the same interface.
- **If screen probes miss budget:** test the id Tech 8 style gather, then the Lite tier.
- Thresholds are my proposals, not published values.

## 8. Licences of open implementations

| Project | Licence seen | Use |
|---|---|---|
| Capsaicin (GI-1.0 to 1.2) | MIT ([CAPS]) | Best candidate for study |
| FidelityFX Denoiser | MIT ([FFXD]) | Study |
| Kajiya | Apache-2.0, archived ([KAJ]) | Study; keep notices if code is ever adapted |
| SHaRC, RTXGI, NRD, RTXDI | NVIDIA RTX SDKs licence, not open source ([SHARC], [RTXGI], [NRD], [RTXDI]) | Documentation only |
| LuxGI | No licence file, so all rights reserved ([LUX]) | Documentation only; states Lumen inspiration |

No project code was read for this report. Licence review by the lead is needed before any code study.

## 9. Source notes and gaps

**Read in full (text and speaker notes):** [L21], [L22], [ML25], [COD26], [GIBS2]. **Large parts:** [KAJ], [ID8].
**Targeted sections only:** [GI1], [RGI], [DDGI], [DDGI2], [SURF21], [ACS], [OW22], [SHARC], [NRD], [LUX].
**Web pages read through an extraction tool, so wording may be paraphrased:** [PERF], [TECH], [UEMAC], [A111374], [A111375], [A211],
[ALLOY], [LOO57], [MINI]. **Search summaries only:** [PS5], [DXR12]. No talk videos were watched.

**Could not access**
- Epic's Fortnite Chapter 4 Lumen article (HTTP 403).
- UE 5.8 release notes: the page returned no body text, so Lumen Lite details are weak.
- PC Gamer's Lumen Lite test (truncated).
- I found no primary talk on Lumen hardware RT at 60 Hz after 2022.

**Not verified:** M4 TFLOPS; Lumen Lite speed; SDF detail-trace deprecation; all DX12 behaviour; skinned refit cost on M4.

**Clean room:** no Unreal source or shaders were opened. The public MegaLights slides include one short history-confidence shader
snippet, visible in the extracted text. It is not reproduced or used here.

## Appendix A. Measurements on this Mac

Apple M4, 10 GPU cores, 16 GB, macOS 26.6.1 (25G76). Throwaway Objective-C++ probe, runtime-compiled Metal shaders. The desktop was
in use (window server, Parsec, Warp), so treat values as indicative. The probe lives in a temporary directory and is not in the repo:
`/private/tmp/claude-501/s/383176657065/scratchpad/bench/` (`main2.mm`, `rt.metal`, `fx.mm`, `run2.txt`, `run3.txt`).

Commands: `tools/heavy.sh ./bench2` and `tools/heavy.sh ./fx`.

- Rays: 921,600 threads; 8 dispatches per command buffer; median of 32 command buffers. Ray generation alone costs 0.35 ms and is included.
- Procedural room with bumpy spheres; the open ceiling lets some rays miss. "2 m" limits ray length.
- MetalFX: 60 frames per case, static synthetic inputs, a fixed compute load per frame to hold GPU clocks, load time subtracted.

```
300 unique BLAS, 6.0 M tris, build total 179.0 ms, 631 MB uncompacted (110 bytes/tri)
[5000 inst, moderate overlap, 300 unique 20k-tri meshes] TLAS build 0.37 ms size 1.03 MB
  diffuse random closest, long                   3.09 ms     281 Mrays/s
  diffuse random closest, 2 m                    1.88 ms     462 Mrays/s
  diffuse random any-hit, long                   1.63 ms     531 Mrays/s
  glossy (5% cone) closest, long                 1.05 ms     829 Mrays/s
  diffuse random closest, long, query API        3.12 ms     278 Mrays/s
trial 0 in 720p:  scaler 1.73 ms (p10 1.65 p90 4.06) | denoised scaler  8.64 ms (p10  8.26 p90 11.36)
trial 1 in 720p:  scaler 1.79 ms (p10 1.70 p90 3.34) | denoised scaler 11.02 ms (p10  8.46 p90 15.30)
trial 0 in 1080p: scaler 2.23 ms (p10 2.22 p90 3.20) | denoised scaler 21.11 ms (p10 17.30 p90 26.46)
trial 1 in 1080p: scaler 2.44 ms (p10 2.25 p90 3.96) | denoised scaler 22.64 ms (p10 18.26 p90 25.94)
```

An earlier, less controlled MetalFX run gave erratic scaler medians (2-62 ms) and denoiser values as low as 4.1 ms at 720p. I read this
as GPU clock and scheduling effects, but did not prove it. Even 4.1 ms would replace only part of our denoising. Re-measure in the engine.

[L21]: https://advances.realtimerendering.com/s2021/Radiance%20Caching%20for%20real-time%20Global%20Illumination%20%28SIGGRAPH%202021%29.pptx
[L22]: https://advances.realtimerendering.com/s2022/SIGGRAPH2022-Advances-Lumen-Wright%20et%20al.pdf
[OW22]: https://advances.realtimerendering.com/s2022/SIGGRAPH2022-Advances-RayTracingOpenWorlds-NetzelCosta.pptx
[ML25]: https://advances.realtimerendering.com/s2025/content/MegaLights_Stochastic_Direct_Lighting_2025.pdf
[PERF]: https://dev.epicgames.com/documentation/en-us/unreal-engine/lumen-performance-guide-for-unreal-engine
[TECH]: https://dev.epicgames.com/documentation/en-us/unreal-engine/lumen-technical-details-in-unreal-engine
[UEMAC]: https://dev.epicgames.com/documentation/unreal-engine/macos-development-requirements-for-unreal-engine
[LOO57]: https://tomlooman.com/unreal-engine-5-7-performance-highlights/
[GI1]: https://gpuopen.com/download/publications/GPUOpen2022_GI1_0.pdf
[CAPS]: https://github.com/GPUOpen-LibrariesAndSDKs/Capsaicin
[FFXD]: https://github.com/GPUOpen-Effects/FidelityFX-Denoiser
[DDGI]: https://jcgt.org/published/0008/02/01/paper.pdf
[DDGI2]: https://jcgt.org/published/0010/02/01/paper.pdf
[RGI]: https://d1qx31qr3h6wln.cloudfront.net/publications/ReSTIR%20GI.pdf
[SURF21]: https://advances.realtimerendering.com/s2021/SIGGRAPH%20Advances%202021%20-%20Surfel%20GI.pdf
[GIBS2]: https://advances.realtimerendering.com/s2024/content/EA-GIBS2/Apers_Advances-s2024_Shipping-Dynamic-GI.pdf
[ACS]: https://advances.realtimerendering.com/s2025/content/Advances%202025%20-%20Raytracing%20the%20world%20of%20Assassin's%20Creed%20Shadows.pdf
[ID8]: https://advances.realtimerendering.com/s2025/content/SOUSA_SIGGRAPH_2025_Final.pdf
[COD26]: https://advances.realtimerendering.com/s2026/content/SIGGRAPH2026%20-%20Micha%C5%82%20Olejnik%20-%20Variable%20Rate%20Ray%20Tracing%20in%20COD%20MW4.pdf
[KAJ]: https://github.com/EmbarkStudios/kajiya/blob/main/docs/gi-overview.md
[LUX]: https://github.com/flwmxd/LuxGI
[SHARC]: https://github.com/NVIDIA-RTX/SHARC/blob/main/docs/Integration.md
[RTXGI]: https://github.com/NVIDIA-RTX/RTXGI
[RTXDI]: https://github.com/NVIDIA-RTX/RTXDI/blob/main/LICENSE.txt
[NRD]: https://github.com/NVIDIA-RTX/NRD
[A111374]: https://developer.apple.com/videos/play/tech-talks/111374/
[A111375]: https://developer.apple.com/videos/play/tech-talks/111375/
[A211]: https://developer.apple.com/videos/play/wwdc2025/211/
[MFST]: https://developer.apple.com/metal/Metal-Feature-Set-Tables.pdf
[MINI]: https://support.apple.com/en-us/121555
[PS5]: https://blog.playstation.com/2020/03/18/unveiling-new-details-of-playstation-5-hardware-technical-specs/
[DXR12]: https://devblogs.microsoft.com/directx/shader-execution-reordering/
[ALLOY]: https://flake.co.in/alloy/benchmarks/
