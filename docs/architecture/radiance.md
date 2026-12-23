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
   -> probe filter and SH -> integrate -> short-range AO -> temporal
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

`engine/render` has it as render mode `radiance`: diffuse GI only. One `RtScene` serves GI and, in both modes, ray-traced
shadows. GI replaces sky ambient and ambient occlusion: `gi_occlusion.slang` passes light on unchanged, and
adding the occlusion of `fast` would darken twice (measured against Cycles at 640x360, places with an occluder within
0.4 m, window_room / cornell / emissive_room: now +4 / +1 / -2 %; with a radius of 0.1 m +2 / 0 / -5 %, of 1 m -36 / -25 /
-37 %). Reflections are missing: below roughness 0.3 a surface reflects
only the sky, also indoors, and above 0.6 the mean light around it. Meshes are the built-in shapes, without textures.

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

## Reflections: known limits (2026-12-23)

`engine/radiance/reflections` is not connected to the renderer yet. An independent review and its CPU models found these limits,
which are not fixed:

- **Small, very bright emissive surfaces.** The density of an aimed ray is stored as a half float of at most 60,000 per
  steradian, and radiance is cut at 60,000 nits. By the model, at roughness 0.2, a 3 mm LED of 50,000 nits comes out 2.5 times
  as bright as it should, one of 1,000,000 nits 0.4 times, a 5 cm bulb of 100,000 nits 0.6 times. RtLights are not affected
  where rays sample them. Way out: store the square root of the density, and radiance times the exposure.
- **3840x2160 internal.** Indirect dispatches there reach 129,600 groups in one dimension. D3D12 allows 65,535; Metal took
  such dispatches so far. 2560x1440 fits, with 57,600. Way out: spread the groups over two dimensions.
- **Pixels that can use a single ray,** as on very thin things and with `resolve` off, are up to 20 % too dark near lamps, by the
  model: if that ray was aimed at the lamp, all other light counts as none.
- **Wide lobes show highlights only on average.** Where a ray's bundle is wider than a cell of the irradiance cache, light of
  RtLights on what it hits comes from the cell, which does not know from where it came.

## Requirements on other modules

- **Materials** must provide a constant-cost hit material: base color, emissive, roughness, metallic and opacity, from
  textures or constants. Any material graph is baked to these for ray hits. Baking reports the approximation error.
- **Assets** track unique ray-tracing triangles and overlap, and warn when limits are exceeded. Unique geometry halved
  the diffuse ray rate in the probe test. Ray proxies may be simplified, and are compared with the raster mesh.
- **RHI** exposes one portable operation: an opaque inline ray in compute. Alpha testing, reordering and micromaps are
  optional capabilities. Dispatch must be indirect-capable. Shaders must not assume a wave width.
- **Render graph** owns aliasing, so Radiance's transient memory is shared with other passes.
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

Results between the columns are reported as such and discussed with the user. The user decided on 2026-12-22 that
Stage 3 does not wait for an Unreal session: it is judged against the path tracer and Cycles, and the two rows that need
Lumen are reported as "not measured", never as passed. A later, optional session (ask the user first) can fill them in.
Until then no claim of matching Lumen is made. Epic lists hardware Lumen on macOS as experimental, so that session captures
both tracing modes if hardware tracing works, and labels them.

## Clean-room and licensing

Study allowed: Capsaicin and FidelityFX Denoiser (MIT), Kajiya (Apache-2.0), with notices if anything is adapted.
Documentation only: SHaRC, RTXGI, NRD, RTXDI, LuxGI. Never: Unreal source or shaders.
