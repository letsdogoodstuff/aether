# Graphics layer evaluation for Aether

Date: 2026-12-22. Machine: Mac mini M4, macOS 26.6.1, Xcode 27.0. Candidate sources were shallow-cloned into
`.toolchain/repos/` and read; no candidate source was modified.

## Recommendation

**Write our own thin RHI, with a Metal backend first.** Shape its interface on D3D12/Vulkan concepts (explicit
barriers, multiple queues, a bindless descriptor model, acceleration structures, inline ray query) so that
**NRI can later serve as the D3D12 and Vulkan backend** behind it (stage 7, to be re-evaluated then). Use slang-rhi as
a reference for Slang reflection and argument-buffer binding, not as a dependency.

Decisive reasons:

- No candidate has all of: Metal inline ray tracing, mesh shaders, async compute, MetalFX and Slang-native binding.
  Radiance on a 10-core M4 needs control over all five.
- **slang-rhi** fits Slang best, but its Metal backend rejects mesh draws, exposes only a graphics queue, has no
  MetalFX, and does not let the engine control synchronization inside the backend.
- **NRI** has the widest Metal feature list, but its Metal backend first appeared on 2026-10-08, and its native shader
  ABI does not match what Slang emits.
- The Metal surface we need is small and was already exercised directly in this spike: argument buffers, pipelines,
  TLAS/BLAS builds, inline ray query and mesh pipelines (`spikes/slang-rhi/host/run_tests.mm`).

**Cost, stated plainly:** we own synchronization, residency, lifetime and validation bugs that a library would have
absorbed. For scale, existing Metal backends are 7.6 k lines (slang-rhi), 10.5 k (wgpu-hal) and 11.6 k (NRI)
(measured with `wc -l`). Ours can start smaller but will not be trivial.

**What would change this:**
- NRI's Metal backend matures (some months of releases) and accepts Slang output without a hand-maintained ABI shim
  or Metal Shader Converter. It would then be the first choice, since it also covers D3D12 and Vulkan.
- slang-rhi gains Metal mesh shaders, a compute queue and native-handle access sufficient for MetalFX.
- Windows/DX12 becomes an early priority. Adopting NRI from the start would then weigh much more.
- Hardware ray tracing and Metal stop being requirements (then Dawn or wgpu-native would do).

## Capability table

Basis: **S** = sourced from the official repository (code or docs read at the commit listed), **M** = measured here.
"No" from a code search means nothing was found, not that it can never be done through native handles.

| | NRI | slang-rhi | NVRHI | The Forge | SDL_GPU | Dawn | wgpu-native |
|---|---|---|---|---|---|---|---|
| Metal backend | Yes, native Metal 4, macOS 26+; new (2026-10-08) (S) | Yes (S, M) | **None** (S) | Yes, mature (S) | Yes (S) | Yes, mature (S) | Yes (wgpu-hal) (S) |
| HW ray tracing on Metal | RT pipelines and inline; Apple9+ only (S) | Inline ray query and AS builds; RT pipelines return not-implemented (S, M) | n/a | Yes (`MetalRaytracing.mm`) (S) | **No** (S) | **No** (S) | wgpu (Rust) has experimental ray query on Metal; **the C API exposes none** (S) |
| Mesh shaders on Metal | Yes (S) | **No**: `NOT_SUPPORTED` (S) | n/a | not checked | No (S) | No (S) | wgpu experimental (S) |
| Bindless | Descriptor heaps, tier 2 (S) | `ParameterBlock`, device pointers (S, M); its bindless descriptor tests are not listed for Metal (M) | Yes on D3D12/VK (S) | Argument buffers, `useHeaps` (S) | No (S) | Experimental resource table (S) | Binding arrays (S) |
| Explicit barriers | Yes (S) | Global barrier and buffer state; Metal syncs encoders with fences internally (S) | State tracking, automatic or manual (S) | Yes (S) | No, automatic (S) | No, automatic (S) | No, automatic (S) |
| Async compute | Multiple queues and queue types (S) | **No**: graphics queue only (S) | Yes on D3D12/VK (S) | Yes (S) | No (S) | No (S) | No (S) |
| MetalFX | Spatial, temporal, temporal-denoised (S) | No (S) | n/a | No use found in the graphics layer (S) | No (S) | No (S) | No (S) |
| D3D12 / Vulkan / WebGPU | Yes / Yes / Yes (S) | Yes / Yes / Yes (S) | Yes / Yes / No (S) | Yes / Yes / No (S) | Yes / Yes / in preview tree (S) | Yes / Yes / is WebGPU (S) | Yes / Yes / is WebGPU (S) |
| License | MIT | Apache-2.0 WITH LLVM-exception | MIT | Apache-2.0 (consoles commercial) | Zlib | BSD-3-Clause | MIT or Apache-2.0 |
| Commits in last 3 months (GitHub) | 339 | 119 | 30 | 1; moved to Codeberg, last commit 2026-08-28 | 900 | 1316 | 2 (wgpu: 401) |
| Latest release | v192, 2026-11-12 | none listed | none listed | 1.63, 2025-03 (GitHub) | 3.4.22 stable, 3.5.2 preview | dated tags, daily | v29.0.1.1 (wgpu is at v31) |
| C++ integration cost (estimate) | Medium: C API, CMake; shader ABI is the real cost | Low: CMake, Slang-native | n/a for macOS | High: framework with own shader language (FSL) and project files | Low, but too limited | High build (538 MB clone), standard `webgpu.h` | Low prebuilt binary, Rust to build |

Repositories and commits read (2026-12-22):

- [NRI](https://github.com/NVIDIA-RTX/NRI) `520ffb5`: `README.md`, `Include/NRI.metal`, `Source/Metal/`
- [slang-rhi](https://github.com/shader-slang/slang-rhi) `8f58663`: `src/metal/`, `include/slang-rhi.h`, `tests/`
- [NVRHI](https://github.com/NVIDIA-RTX/NVRHI) `648f745`: `README.md` ("works on Windows and Linux"), `src/`
- [The Forge](https://github.com/ConfettiFX/The-Forge) `8c36842`, [Codeberg](https://codeberg.org/The-Forge/The-Forge) (only its activity was checked there)
- [SDL](https://github.com/libsdl-org/SDL) `3bb7b4f`: `include/SDL3/SDL_gpu.h` (FAQ: no near-term ray tracing or mesh shaders), `src/gpu/`
- [Dawn](https://github.com/google/dawn) `622f96898`: `src/dawn/native/metal/`, `src/dawn/dawn.json`
- [wgpu-native](https://github.com/gfx-rs/wgpu-native) `418b61e`: `ffi/wgpu.h`, `Cargo.toml`
- [wgpu](https://github.com/gfx-rs/wgpu) `33b2d00`: `wgpu-hal/src/metal/adapter.rs`, `wgpu-types/src/features.rs`, `examples/features/src/ray_*`. The feature doc comment still says ray query is Vulkan only; the Metal adapter code enables it.

## slang-rhi: build and run (measured)

Built against the local Slang 2026.24.2 with Vulkan, WebGPU, CPU and CUDA off. The only download was Apple's
`metal-cpp`, hash-pinned in its CMake. Build took 23 s wall at 6 jobs.

Run: `-select-devices=metal`, filter `ray-tracing*`, `acceleration-structure*`, `*parameter-block*`, `bind-pointers*`
(`results/slang_rhi_rt_tests.txt`). doctest reports 76 of 76 passed, but it counts skips as passes:

- **15 executed and passed**, including `acceleration-structure-pre-transform` and
  `acceleration-structure-release-and-rebuild`, which trace with inline `RayQuery` on Metal, plus the parameter block
  and pointer binding tests.
- **61 skipped** with `ray tracing not supported`: the ray tracing *pipeline* tests, including
  `ray-tracing-triangle-intersection`. slang-rhi has no ray tracing pipelines on Metal.

The windowed `path-tracer` example (it uses `RayQuery`) was not built: examples were off.

## NRI: why it was not built or run

Its ray tracing samples ([NRISamples](https://github.com/NVIDIA-RTX/NRISamples)) compile HLSL to DXIL and convert with
Apple's Metal Shader Converter on macOS. That converter and `dxc` are not installed here, so **no NRI code was executed
and every NRI cell above is sourced only.**

The alternative is native `.metallib` shaders following `Include/NRI.metal`: a resource heap at `buffer(0)`, sampler
heap at `buffer(1)`, root data at `buffer(2)`, and acceleration structures reached through a 64-byte
`NriAccelerationStructureHeader`. Slang's Metal output uses sequential `buffer(n)` bindings and a plain
`acceleration_structure` argument (measured, see the Slang report). So Slang kernels would need a shim or a custom
layout. This mismatch is an inference from the documented ABI, not a tested failure.

The route Slang → DXIL → Metal Shader Converter → NRI is untested and adds two tools to shader hot reload.

## Design notes for our RHI (from this spike)

- Bindless: Tier 2 argument buffers, resources written as `gpuAddress` / `gpuResourceID`, residency through
  `MTLResidencySet`. Matches what Slang emits for `ParameterBlock` and `DescriptorHandle`.
- Barriers: keep them explicit in the interface even where Metal could track hazards, so D3D12/Vulkan map cleanly.
  slang-rhi's source notes that a fence round trip between encoders costs about 10x a memory barrier (S,
  `src/metal/metal-command.cpp`); measure that before choosing a model.
- MetalFX and async compute are first-class in the interface from the start, not added through native handles later.
- Metal 3 or Metal 4 command model: not evaluated here. Decide before writing the backend.

## Reproduce

```sh
mkdir -p .toolchain/repos && cd .toolchain/repos
for r in NVIDIA-RTX/NRI NVIDIA-RTX/NVRHI shader-slang/slang-rhi ConfettiFX/The-Forge libsdl-org/SDL \
         gfx-rs/wgpu-native gfx-rs/wgpu google/dawn; do git clone --depth 50 https://github.com/$r.git; done
cd ../..
tools/heavy.sh spikes/slang-rhi/scripts/build_slang_rhi.sh
tools/heavy.sh .toolchain/repos/slang-rhi/build/slang-rhi-tests -select-devices=metal \
  -tc='ray-tracing*.metal,acceleration-structure*.metal,*parameter-block*.metal,bind-pointers*.metal'
# activity counts
gh api "repos/<owner>/<name>/commits?since=2026-09-22T00:00:00Z&per_page=100" --paginate --jq '.[].sha' | wc -l
```

`docs/dependencies.md` was not edited: nothing here is adopted yet. slang-rhi and metal-cpp (both Apache-2.0) were used
only for this evaluation.
