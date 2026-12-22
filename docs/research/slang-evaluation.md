# Slang evaluation for Aether (Metal first)

Date: 2026-12-22. Machine: Mac mini M4, macOS 26.6.1, Xcode 27.0, `metalfe-32023.921.6`. Slang 2026.24.2
(`.toolchain/slang`). All "measured" rows come from `spikes/slang-rhi/`; raw output is in `spikes/slang-rhi/results/`.

## Recommendation

**Adopt Slang as the single shader language, using its direct Metal output.** Inline `RayQuery` works on Metal: it
compiles with `xcrun metal`, runs on the M4, and matches a CPU reference. No fallback path is needed for it.

Adopt it with these rules (each comes from a failure measured below):

1. **Shadow and visibility rays must not use `RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH>` on Metal.**
   Slang drops the flag silently; at 2 M triangles this cost 2.65x. Use a small Slang function that wraps native MSL
   (`bench/trace_intrinsic.slang`), and report the bug upstream.
2. Bindless: use `DescriptorHandle<T>`, raw pointers, or sized arrays in a `ParameterBlock`. Unbounded
   `Texture2D t[]` produces invalid MSL.
3. A mesh shader output struct must not be the same type as the fragment input struct.
4. Pin the Slang version and keep `scripts/compile_all.sh` + `scripts/run_metal.sh` as an upgrade gate. Compiling
   is not enough: two of the defects found here are silent or appear only at pipeline creation.
5. Hot reload compiles on a background thread and swaps the pipeline when ready.

**What would change this:** a Slang defect in RayQuery or argument-buffer layout that the intrinsic escape hatch cannot
work around; a measured, significant GPU cost of Slang MSL against hand-written MSL in real Radiance kernels (none
seen in the small trace kernel below); or the project dropping every non-Metal target, which would remove most of the
reason to use Slang.

## Capability table: Metal

"Executed" means compiled with `slangc -target metal`, then `xcrun metal -std=metal3.2`, then run on the M4 with
results checked, under Metal API validation and again with shader validation.

| Feature | Basis | Result |
|---|---|---|
| Compute, constant buffers, structured buffers | measured | Executed, correct |
| `groupshared`, barriers, buffer and groupshared atomics (32-bit) | measured | Executed, correct |
| Vertex + fragment, vertex descriptor, texture sampling | measured | Executed, correct |
| `ParameterBlock` as argument buffer (two blocks, nested struct, mixed data and resources) | measured | Executed, correct. Host writes `gpuAddress`/`gpuResourceID` directly; reflection offsets match |
| Bindless: sized arrays in a `ParameterBlock` (128 textures + 128 buffers) | measured | Executed, correct |
| Bindless: `DescriptorHandle<T>` stored in a buffer | measured | Executed, correct |
| Bindless: raw pointers stored in a buffer | measured | Executed, correct |
| Bindless: unbounded global arrays | measured | **Fails**: Metal compile error (below) |
| Wave ops (lane count/index, sum, prefix sum, max, read first, ballot, any) | measured | Executed, correct. SIMD width 32 |
| 16-bit float and int, storage and arithmetic | measured | Executed, correct |
| Texture read-write (r32f, rgba16f), 32-bit texture atomics | measured | Executed, correct (notes below) |
| Mesh + amplification (object) shaders | measured | Executed, correct **only with separate output/input struct types** |
| Inline `RayQuery`, instanced TLAS, compute | measured | Executed, 0 mismatches against CPU reference over 64 rays |
| RayQuery: AS inside a `ParameterBlock`, non-opaque candidate rejection, procedural AABB, object/world transforms, rotated instance | measured | Executed, 0 mismatches |
| RayQuery in a fragment shader | measured | Executed, 0 mismatches |
| RayQuery accept-first-hit flag | measured | **Silently ignored** |
| RayQuery `*InstanceContributionToHitGroupIndex`, `CandidateProceduralPrimitiveNonOpaque` | measured (compile) | **Unavailable** (`error[E36107]`). Use a per-instance data buffer instead |
| Other RayQuery accessors, `Abort`, template flags | measured (compile only) | 28 of 31 probes compile (the 3 misses are the row above); `results/rayquery_probe.txt` |

Not tested: front-facing-true triangle hits (only back-facing occurred), intersection function tables, ray tracing
pipelines, motion, curves, indirect dispatch, 64-bit atomics, MSL 4.0, wave ops outside compute.

## Failures, exactly

**Unbounded arrays** (`shaders/bindless_unbounded.slang`):

```
error: flexible array member 'textures_0' with type 'texture2d<float, access::sample>[]' is not at the end of struct
```

**Accept-first-hit dropped.** The generated MSL passes the flag (`_slang_ray_flags_to_intersection_params((4U))`)
but that helper has no case for `0x04`, so `accept_any_intersection` is never called. The helper on the default branch
of [hlsl.meta.slang](https://github.com/shader-slang/slang/blob/master/source/slang/hlsl.meta.slang) also has no
reference to `accept_any` (sourced, fetched 2026-12-22). A quick GitHub issue search found no report; not exhaustive.
The result stays correct, so no test that only checks hits will catch it.

**Mesh shader linking** (`shaders/mesh_shared_struct.slang`). When one struct is both mesh output and fragment input,
the mesh side loses `[[user(COLOR)]]`. `xcrun metal` accepts it; pipeline creation fails:

```
Fragment input(s) `user(COLOR)` mismatching mesh shader output type(s) or not written by mesh shader
```

**Deep expression chains** (`shaders/chain.slang`). 300 consecutive `x = f(x);` are folded into one nested
expression: `error : bracket nesting level exceeded maximum of 256`. Generated material code could hit this.

**Smaller points (measured):**
- Every global is added to every entry point of a module. The fragment shader in `rayquery_full.slang` demanded the
  compute output buffer. Keep resources in `ParameterBlock`s and entry points in focused modules.
- `RWTexture2D` becomes `access::read_write` even if only written (so the texture needs `ShaderRead` usage), and each
  access is wrapped in `texture.fence()`. GPU cost not measured; prefer `WTexture2D` for write-only targets.
- The `ISession` must outlive a linked program; `getLayout()` after releasing it crashed in `recursive_mutex::lock`.

## Fallbacks for ray tracing

RayQuery did not fail, so these are escape hatches, checked because of the dropped flag.

| Path | Basis | Result |
|---|---|---|
| (a) Slang → SPIR-V → SPIRV-Cross MSL | measured | Both ray query shaders execute with 0 mismatches. Honors accept-first-hit. Changes the binding model to descriptor-set argument buffers. Fails on `DescriptorHandle` (`Runtime sized variables must be in device storage argument buffers`) |
| (b) Slang `__requirePrelude` + `__intrinsic_asm` wrapping native `intersection_query` | measured | Works; speed equals hand-written MSL. **Recommended escape hatch** |
| (c) Hand-written MSL kernels | measured | Works (`bench/trace_native.metal`). Linking them behind a shared Slang interface inside one kernel was not tested; (b) covers that need |

## Ray throughput: Slang MSL against hand-written MSL (measured)

1,048,576 incoherent rays, random triangle soup, one instance, opaque geometry, 8x8 threadgroups, median of 30
dispatches after 3 warm-ups, GPU command buffer time, validation off, under `tools/heavy.sh`. No render mode or
resolution applies: this is a synthetic kernel, not a frame. All variants agreed on hit/miss and closest distance.

| Kernel | 200 k triangles | 2 M triangles |
|---|---|---|
| Slang RayQuery, closest hit | 8.62 ms | 51.11 ms |
| MSL `intersection_query`, closest hit | 8.60 ms | 51.67 ms |
| MSL `intersector`, closest hit | 8.35 ms | 48.34 ms |
| Slang RayQuery with accept-first-hit flag | 8.75 ms | **51.09 ms** |
| Slang intrinsic wrapper, any hit | 7.03 ms | 19.29 ms |
| MSL `intersection_query`, any hit | 7.24 ms | 19.28 ms |
| MSL `intersector`, any hit | 6.91 ms | 18.64 ms |

`intersector` was 3 to 7% faster than `intersection_query`; worth remembering for the hottest Radiance kernels.

## Other targets (measured on macOS: compile and offline validation only)

| Shader | SPIR-V (`spirv-val`, vulkan1.3) | WGSL (`naga` 31.0.1) | HLSL (sm_6_6 text) | DXIL |
|---|---|---|---|---|
| compute_portable, paramblock, raster | valid | valid | emitted | not produced |
| compute (HLSL-style `InterlockedAdd` on `groupshared uint`) | valid | Slang error; use `groupshared Atomic<uint>` | emitted | not produced |
| bindless_handle, bindless_unbounded | valid | naga rejects: `wgpu_binding_array` not enabled | emitted | not produced |
| bindless_array | valid | Slang: arrays of resources unsupported | emitted | not produced |
| wave | valid | naga 31 rejects the `subgroups` enable (tool limit; Tint untested) | emitted | not produced |
| pointers | valid | **Slang exits 0 but emits invalid WGSL** | emitted | not produced |
| types16 | valid | 16-bit integers unsupported | emitted | not produced |
| texrw | valid | texture atomics unsupported | emitted | not produced |
| mesh | valid | unsupported | emitted | not produced |
| rayquery, rayquery_full | valid | unsupported | emitted | not produced |

DXIL: every attempt ends with `error[E00100]: failed to load downstream compiler 'dxc'`; the macOS Slang package ships
none. **DX12 is unvalidated**: HLSL text was not compiled by DXC, and nothing ran on Windows. Vulkan and WebGPU
output was not executed on those APIs.

WebGPU will need its own shader permutations (no ray query, mesh shaders, 16-bit ints, or bindless as written here).
Slang does not make that gap disappear.

## Compile times and runtime API (measured)

`slangc` process per small shader: about 0.1 s wall. In-process (`host/reload.mm`, median of 10 edited reloads):

| Kernel | Slang → MSL | MSL → `MTLLibrary` | Pipeline | Total |
|---|---|---|---|---|
| Ray query kernel (8 KB MSL) | 14 ms | 31 ms | 65 ms | 110 ms |
| Synthetic 300-function kernel (221 KB MSL) | 133 ms | 177 ms | 2895 ms | 3.2 s |

- `createGlobalSession`: about 70 ms once.
- Metal caches by source on disk. Re-timing identical source reports near 0 ms, so the harness salts every run.
- The synthetic kernel is a stress case, not a prediction. Still, Metal pipeline creation, not Slang, dominated.
- In-process recompile works: fresh `ISession`, `loadModuleFromSourceString`, `getEntryPointCode`, then
  `newLibraryWithSource`. Diagnostics come back as text.
- Reflection works through the API and `slangc -reflection-json`: parameter indices, argument-buffer ids, field byte
  offsets, thread group size.
- `-target metallib` also works directly (it calls the installed Metal toolchain).

## Reproduce

```sh
cd spikes/slang-rhi
scripts/compile_all.sh                        # all targets; results/compile.tsv, results/spirv_val.txt
scripts/probe_rayquery.sh                     # RayQuery accessor probes
# SPIRV-Cross, needed by cross.sh (build once):
git clone https://github.com/KhronosGroup/SPIRV-Cross ../../.toolchain/repos/SPIRV-Cross
../../tools/heavy.sh sh -c 'cmake -S ../../.toolchain/repos/SPIRV-Cross -B ../../.toolchain/repos/SPIRV-Cross/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSPIRV_CROSS_ENABLE_TESTS=OFF && cmake --build ../../.toolchain/repos/SPIRV-Cross/build -j6 --target spirv-cross'
scripts/cross.sh
../../tools/heavy.sh scripts/run_metal.sh     # execute everything; mesh_shared_struct is an expected failure
MTL_SHADER_VALIDATION=1 ../../tools/heavy.sh scripts/run_metal.sh
../../tools/heavy.sh sh -c 'scripts/bench.sh 200000 && out/bench out 2000000'
../../tools/heavy.sh scripts/reload.sh
```

Third-party code used by the spike, for `docs/dependencies.md` (not edited here): Slang 2026.24.2 (Apache-2.0 WITH
LLVM-exception), SPIRV-Cross `41c2648` (Apache-2.0).
