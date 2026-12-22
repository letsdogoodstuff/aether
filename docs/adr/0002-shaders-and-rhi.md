# ADR 0002: Slang shaders and our own thin RHI

Status: accepted, 2026-12-22. Evidence: `docs/research/slang-evaluation.md`, `docs/research/rhi-evaluation.md`. The lead
re-ran the Metal shader tests (all pass, 0 ray mismatches) and the ray benchmark.

## Shaders

All shaders are written in Slang 2026.24.2, using its direct Metal output. This replaces the plan's earlier assumption
that ray tracing would need hand-written Metal: inline `RayQuery` runs correctly on the M4.

Rules, each from a measured failure:
1. Visibility rays go through `trace_any()`, a wrapper over native MSL. Slang silently drops the accept-first-hit flag on
   Metal, which made shadow rays about 2.65x slower at 2 M triangles. A test asserts the generated MSL stops at first hit.
2. Resources live in `ParameterBlock`s; bindless uses `DescriptorHandle` or sized arrays, never unbounded arrays.
3. Mesh output and fragment input are separate struct types.
4. Entry points sit in small modules, since every global is added to every entry point.
5. Slang upgrades must pass the shader conformance tests, which run on the GPU and not only compile.
6. Reload compiles off the main thread. A 110 ms reload was measured for a small ray kernel.

## RHI

We write our own, Metal first. No library offers inline ray tracing, mesh shaders, async compute, MetalFX and Slang
binding together on Metal. The interface follows D3D12 and Vulkan concepts so another backend fits later.

- Explicit barriers and queues, bindless by default, indirect dispatch, GPU timers on every pass.
- Inline ray tracing in compute only. No ray-tracing pipelines or shader tables.
- Capabilities are queried and listed; a missing one is an error, not a silent fallback.
- Metal 4 command model, since macOS 26 is the baseline and its explicit barriers match the interface. The RHI agent
  first confirms that Slang output, acceleration structures and the MetalFX scaler work under it, and falls back to Metal 3 if not.
- NRI is re-evaluated in Stage 7 as a DX12 and Vulkan backend. Its Metal backend is about ten weeks old today.

## Costs accepted

We own synchronization, residency and lifetime bugs. Existing Metal backends run 7,600 to 11,600 lines. WebGPU will need
its own shader variants, since it has no ray queries, mesh shaders or bindless as used here. DX12 is unvalidated: Slang
emitted HLSL, but nothing compiled it to DXIL.
