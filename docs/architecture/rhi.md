# RHI and shader pipeline

Code: `engine/rhi` (interface and Metal 4 backend) and `engine/shader` (Slang). Decisions: `docs/adr/0002-shaders-and-rhi.md`.
Numbers are measured on the Mac mini M4 (macOS 26.6.1, Xcode 27.0) unless marked otherwise. DX12 is unvalidated.

## Parts

| Target | Contents | Links Slang |
|---|---|---|
| `aether_rhi` | `Device`, `CommandList`, handles, `ShaderProgram`. Checks, messages, lifetime and timings in `src/shared/`; Apple's types only in `src/metal/`, Windows' only in `src/d3d12/` | no |
| `aether_shader_package` | reads and writes compiled programs. All the Player needs | no |
| `aether_shader` | `Compiler` (cache, diagnostics, reflection), `PipelineSet` (reload) | yes |
| `aether_shaderc`, `aether_add_shaders()` | build-time packages with prebuilt metallibs | yes |

Two backends, and a program has one of them, so no virtual interface: `Device` and `CommandList` hide their state behind a pointer.
`src/shared/` is compiled with the backend's `internal.h`. It checks every call and keeps the objects; the backend only encodes. So an
error has the same text on both systems, and what D3D12 forbids fails on the Mac already.

- **Handles** are an index and a generation. `Owned<H>` owns one. A stale handle is a `not_found` error.
- **Recording** never fails at the call. `submit` returns all errors with their pass path and then executes nothing.
- **A lost device.** The first GPU error that Metal reports, or a `wait` that ends after ten seconds in which the GPU finished
  nothing, loses the device: `Device::lost()` has the reason, and `begin_commands`, `submit`, `wait`, `acquire` and `present`
  fail with it at once (`device_lost`), also for work that was finished. Only a new device helps: `CaptureService` and
  the window make one, while the scene and the simulation, which are on the CPU, go on. The ten seconds stand still while the
  Mac sleeps, and `wait` looks again for half a second before it calls the device lost, as the reports come late after the
  process was paused. It listens to Metal's report alone, not to the queue's event, which a failed submission seems not to
  signal: on 2026-12-23 a test waited ten seconds for each picture after a GPU timeout. The reason names the work that
  failed: label, queue, age, passes and what it waited for, then up to four others that were not finished, and when the last
  MetalFX scaler was made. Tests lose a device with `engine/rhi/src/testing.h`; what a new device does after a real GPU
  timeout is **unvalidated**.
- **GPU errors** also go to the `Logger`. Metal 4 on the M4 does
  not report writes to an invalid, freed or evicted address: `MTL4CommitFeedback.error` stayed nil for all of them. Shader
  validation logged each one, so run it on every new shader.
- **Binding** is by slot, in the order the shader declares its globals. A global is a `ParameterBlock`, a buffer or an
  acceleration structure. Everything else sits in a block as an 8-byte `Descriptor`, or anywhere in memory (bindless).
  `check_block` compares a C++ struct with the reflected block: the members by name, and inside nested structs, arrays and
  matrices the place and size of every number. It cannot see names there, so two exchanged floats pass, and padding between
  members must be declared on both sides. Looking into a struct needs Clang's structured binding packs; another
  compiler would refuse every nested struct, so the Windows stage needs clang-cl, or a "not checked" there. A `ConstantBuffer`
  may not contain resources, since nothing would bind them. `shader.blocks` compares all blocks of the engine without a GPU;
  a new shader fails it until its struct is named there. What buffers hold is not compared.
- **Timers** cover each named pass from the end of what ran before it in the list to the end of its last command, so the passes
  of a frame add up. A Metal timestamp waits for the dispatches and draws before it and does not hold back the work after it:
  at the start of a pass, 11 of 135 were taken late, and passes of 3.6 ms read as little as 0.2 ms. So timestamps are only
  taken after work, and the first pass starts when Metal's commit feedback says that the list did. A timestamp does not wait
  for copies, fills and structure builds: a pass with only a 16 MB fill read as 0 ms or not at all in 54 of 60 lists. After
  those it gets an encoder of its own behind a barrier, so a pass that ends with them does not overlap the next one while
  timers are on. With many lists in flight Metal sometimes returns 0 for the timestamp of a finished list. A time that
  cannot be right, 0 ms included, has `measured = false`. `gpu_time` gives the feedback's own time for a list, without
  timestamps. Compute work that is all of a list takes longer than the same work with more behind it, by both measures: 2.5 to
  2.9 ms instead of 2.4 to 2.5 ms; why is not known, and fills do not show it.
- **Capabilities** are listed by `Device::capabilities()`; using a missing one is a `capability_missing` error.
  `Device::why_not()` says why one is missing. `DeviceDesc::disable` hides them for tests.

## Synchronization

- Commands may overlap and reorder. `barrier(before, after)` orders everything before it against everything after it, in
  the same pass, later passes and later submissions to that queue. Consecutive barriers merge.
- `Use` names stage, access and layout in one value. Buffers and acceleration structures need no names; textures do, and
  their use is tracked per mip within a list and checked at `submit`. A wrong `before` is an error, even though Metal has
  no layouts, so that such bugs do not wait for D3D12. Access through a descriptor cannot be checked.
- Whether a texture has the right use, and whether an acceleration structure was built, is decided by the order of `submit`,
  so lists may be recorded in parallel and in any order.
- `activate` starts using a placed texture over memory that others used. Its contents are undefined.
- Queues: graphics and compute. `submit(list, waits)` orders across them. Barriers on the compute queue cannot name vertex,
  fragment or attachment uses.
- A texture is in read uses or in one write use, never in both, and only in uses that its usage flags allow. Compute and fragment
  writes go together. Depth that is tested and not written needs `DepthAttachment::read_only`, unless the same list brought it to
  `Use::depth_read`.
- Upload memory is never written by the GPU. Readback memory is only written, by copies: a shader writes to a buffer in GPU
  memory, and a copy follows.
- A barrier also passes on what its first stage was made to wait for, even if nothing ran in that stage. Metal does not do that
  by itself, and D3D12 defines it only for a barrier whose first stages contain all second ones of the barrier before it [8], so
  each list tracks it. On Metal the earlier lists are unknown at the start of one, and the first barrier from a stage waits for
  all of them; on D3D12 a list begins when those before it on its queue are over [8]. Metal's part cost nothing measurable in
  fast mode and about 0.1 of 12.7 ms in radiance mode.
- A barrier of a texture orders the use of that texture alone. On Metal it orders all else between the two stages too, on D3D12
  it does not: a buffer needs one of its own.
- Nothing checks the barriers of buffers. To look for a missing one, run the same thing with `AETHER_FULL_BARRIERS=1` in the
  environment: each command then waits for all before it, in earlier lists too. If a picture or a number then differs from that of a
  normal run by more than two normal runs do, look for a missing barrier. Equal ones prove nothing: a race may go well. Draws of one
  rendering, and the two queues against each other, stay as they are.
- `AETHER_LIST_TIMES=100` tells on stderr of every command list that held the GPU for 100 ms or longer. Windows resets a graphics card
  that a list holds for more than two seconds, for every program that draws
  (https://learn.microsoft.com/en-us/windows-hardware/drivers/display/timeout-detection-and-recovery).
  With it on, a pass whose time cannot be is told of as well, with its timestamps: `PassTiming::measured` is false for it, and lists of
  passes leave it out. That is rare: on the M4 one pass of 13,068 in the same test (2026-12-24). GPU tests run with it, at 1000 ms.

## Swapchain

- `acquire` returns a texture in `Use::none`; bring it to `Use::present` before `present`. Resize with `configure_swapchain`.
- With `vsync`, a `CAMetalDisplayLink` [M1] on a thread of its own offers one image per refresh, and `acquire` waits for it. It
  follows the window to other displays and stops while the window is hidden. `acquire` then fails with a retryable error. After
  eight images that nobody took the link is paused, so a program that draws nothing is not woken.
- Measured in a 640x360 window at 100 Hz, from `acquire` to the display: 30 ms, against 39 ms with `nextDrawable` and three
  images. With two images `nextDrawable` took 29 ms, but fell to half the rate when a frame took 4 ms of CPU and most of a
  refresh of GPU time. `frame_latency` sets `preferredFrameLatency` [M2]. With 2, at half the display's rate, the time at which a
  picture is shown was 50 ms after the offer instead of 30 ms.
- `present_timings` says when each image was shown, from `presentedTime`. A dropped image has none, and a virtual display
  (seen with a streaming one) never reports it.
- `hdr` needs `rgba16_float` (linear, 1 is SDR white) or `rgb10a2_unorm` (HDR10). The layer's settings are tested, but no
  display here can show more than SDR white, so what HDR looks like is unvalidated.

## Block formats

BC1, BC3, BC4, BC5, BC6H and BC7 need `Capability::bc_textures`. They are for sampling only, and the size of the first mip must be
a multiple of 4, as D3D12 demands without an optional feature [13]; smaller mips may end inside a block. `row_bytes` and
`row_count` count in blocks, for copies and buffers alike. The tests compare 23,904 texels per format with a CPU decoder: BC6H and
BC7 match exactly, the others within 2.0 to 2.6 of 255, which is inside the tolerance of Direct3D [14].

## Lifetime and memory

- Destroying an object makes its handle stale at once. The memory goes when every list begun before that moment has
  finished or was dropped. Holding an unsubmitted list therefore holds memory; `MemoryReport::awaiting_release` shows it.
- A TLAS keeps its BLASes alive, a BLAS its vertex and index buffers for rebuilds (a compacted one only with
  `allow_refit`), a placed texture its heap, a pipeline its intersection arguments. Descriptors in memory keep nothing alive.
- Everything is resident until `set_resident(false)`; `MemoryReport::resident` counts it. Upload and scratch memory
  belongs to the list and is reused; what a list needed beyond its keep size is freed when it finishes. Unused lists keep at
  most 128 MiB together, there are at most 64 of them, and one that was not needed for 256 lists goes.
- New memory has to be made resident, and the thread that asks first waits for the system: 0.3 ms for 16 MB, 1.2 ms for 64 MB,
  6.2 ms for 256 MB (measured on the M4 with Metal alone, median of 7; private and shared buffers and heaps alike). So on Metal
  `create_*` does this before it returns, from 1 MB on, with a residency set of its own that the set of the queues then takes
  over for 0.001 ms. Whoever must not wait, such as the thread of the window, has large things made on another thread and takes
  them over when they are there. Meanwhile a residency commit elsewhere took at most 1.0 ms beside one piece of 256 MB, and 0.53
  ms beside pieces of 64 MB or less. A BLAS that needs more than 8 MB of scratch memory brings that of its first build along.
- The set of the queues is committed before every submission, as before, so nothing is used before it is resident, also if the
  system puts off what was asked ahead. If that commit takes more than 1 ms, the log tells how long it held up the submission.
- Destroying the `Device` waits for the GPU, up to ten seconds, also if a list is still open; if the device is lost, one second.
  If the GPU is still not through, everything the device had is leaked, as Metal ends the process when a command allocator in
  use is freed. The logger is not used after that.

## Shaders

- `Compiler::compile` is thread-safe and serial. Cache key: path, options, Slang version and the content of every file read,
  including places where an include was looked for and not found, and for a metallib what `metal --version` says. Results with
  warnings are not cached. Above `CompilerDesc::max_cache_bytes` (256 MiB) the entries that were not used for longest go. A
  hash over the whole package, header included, finds damaged files.
- `PipelineSet` swaps pipelines only in `apply()`, and only for working ones. Slang and Metal errors both name the
  `.slang` file and line.
- `import aether.trace;` gives `trace_any` and `trace_closest` (all triangles opaque). `import aether.trace_alpha;` gives the
  `_alpha` variants, which run `aether_alpha_accept` through the one intersection function a pipeline can have.
  `RayQuery` still works, but is slower for alpha tests and does not stop at the first hit.

Rules, each from a failure seen here with Slang 2026.24.2:

1. Matrices: write `mul(vector, matrix)` for an `aether::Mat4`. A column-major layout is silently ignored inside a
   `ParameterBlock` on Metal but not inside a buffer, so the compiler fixes the row-major layout, where all agree.
2. A mesh output struct must share no type with any other stage's input or output. Otherwise the pipeline fails to link.
3. A block with a `DescriptorHandle` field cannot be used with `RayDesc`: the generated Metal does not compile. Use the trace
   helpers, or plain resource fields, which have the same layout.
   Where neither will do, as in a fragment shader with alpha tests, declare `RayDesc` for Metal with `__requirePrelude`:
   `shaders/light_through.slang` does. That can go when a newer Slang emits the declaration.
4. `SV_InstanceID` starts at 0. Read `SV_StartInstanceLocation` for `first_instance`.
5. In a program that traces rays, no atomic operation that gives one word, the same for the whole group, a value that rays decide:
   neither in `groupshared` memory nor in a buffer. Metal may do it with what the first thread of each 32 has, and the other 31 are
   lost. Not Slang's fault: Apple's intermediate code is still right, so the fault is in the compiler for the GPU, which comes with
   macOS. What is right instead:
   - each thread writes to a place of its own, plainly, and one thread puts them together after the barrier (`glass_gather.slang`);
   - the ray only decides whether the operation is done, and its value is a constant: `if (hit) InterlockedAdd(count, 1);`
   - the threads of a group write to different words, as those that look up a cell by position do.

   Measured on an M4 with macOS 26.6.1, in plain Metal without Slang or the engine: 80 of 864 small programs are wrong. In each of
   them the value comes from hits and misses alone (1 or 0, a bit for each of seven rays, the number of rounds until a ray misses)
   and the word is the group's or one for all. With 8 words a group, with a primitive's number in the value, or with a constant, none
   is. But the shader where this was found also had in its value which lamps reach a pixel, and was wrong: so do not rely on what is
   mixed in. **Shader validation may hide it**: it did for `groupshared` memory (0 of 288, against 64) and in `rhi.raytracing`, but
   not in these 864.
   `shader.portable` fails for every program with rays and an atomic on `groupshared` memory, and for those with one elsewhere whose
   value is no constant, until the entry is listed there with why it is right. `rhi.raytracing` tells whether a system has the fault.

## Warnings of Apple's and Microsoft's compilers

Slang hands its output to Apple's compiler for a metallib and to Microsoft's for DXIL. What those warn about, often variables that Slang
made itself, is an **error in a build**: `aether_shaderc` fails. It is a **warning at run time**, in `shader::Compiler`, which the tests, the labs
and reloading use: the program is made, and the log has one line with the shader's name, the number of warnings and the first of them, once
for the same ones. That is so with Apple's compiler. Microsoft's never warns here: Slang 2026.24.2 always calls it with `-no-warnings`,
which no option takes back, so only its errors arrive. An export compiles the shaders that are built as Metal source with Apple's
warnings off, as before.

## Pipelines made ready

So that the very first start of a program compiles none, pipelines can be compiled when it is built (Metal only; D3D12 says in
the log that it does not):

1. A device with `DeviceDesc::record_into` remembers what it makes, and `Device::write_pipeline_script` describes it for Apple's
   `metal-tt`. The script names files, so while it records, the backend writes each metallib to one and loads it from there.
2. `shader::compile_pipelines` runs `metal-tt`, which compiles for any type of GPU, and `rhi::pack_pipelines` packs the result for
   one type (lzfse) behind a head with the sizes and two SHA-256 sums. The tool comes with Xcode's Metal toolchain:
   `xcodebuild -downloadComponent MetalToolchain`. Without it there are no ready pipelines, and the tests of them are skipped.
3. A device with `DeviceDesc::ready` looks for its own type (`Device::gpu_type`), compares the first sum, unpacks into the cache
   folder, beside the name and then renamed, and compares the second one, on every start. Then it opens the archive.
4. Each pipeline is asked for in the archive itself. What it does not have is compiled as ever, one at a time.
   `Device::pipelines` counts both and names what was compiled.

If any of this fails, the log has one line with the reason and everything is compiled as without it.

What it is worth, on the exported vault (Mac mini M4, macOS 26.6.1, release, 1280x720 drawn and shown, version H with this, 2026-12-24).
From the start of the process to the first picture that the display showed; three first starts each by turns, every one with an
app id that was never used before, because the system keeps compiled programs by it. (The commit that brought the archive says that
the screen was streamed meanwhile. That was a mistake: nobody was connected.)

| First start | radiance mode, 100 pipelines | fast mode, 56 pipelines |
|---|---|---|
| without | 7.12, 6.77, 6.29 s | 1.99, 1.84, 2.55 s |
| made ready | 0.52, 0.40, 0.37 s | 0.29, 0.32, 0.30 s |

Second starts took 0.34 to 0.37 s and 0.25 to 0.30 s either way. The file for one type of GPU has 2.1 MB in an app of 40.7 MB, and the
whole export took 6 to 11 s. Ten starts of the test program and its player under names that were never used, five of them with
API validation, compiled nothing (416 pipelines ready) and none crashed.

Measured on macOS 26.6.1 with a program outside the engine:

- **Metal does not check an archive.** 300 KB of noise ended the process inside `newArchiveWithURL` (segmentation fault), and one
  with overwritten bytes was opened and used without an error. Of 16 that ended too early, 3 ended the process, 5 were used
  and 8 refused. Hence the sums. Empty, missing and for another GPU, it is refused with an error.
- `metal-tt` compiles for the newest system it knows, which macOS 26 refuses: it needs `-target air64-apple-macos26.0`. Its
  input has to be named `*.mtl4-json`. For several types it writes one file that `metal-lipo` takes apart; for one type a plain
  file, which `metal-lipo` refuses.
- With API validation on, the script has a field `shader_validation_configuration`, empty, that `metal-tt` refuses.
  `write_pipeline_script` leaves it out; if it ever says something, that is logged and nothing is written.
- `lookupArchives` in `MTL4CompilerTaskOptions` works too, but says nothing about what is missing.
- **Do not let Metal write the archive itself.** A compiler that records with `CaptureBinaries` ends the process in
  `MTLHashKey::getHashTools`, below `MTLCompilerFunctionRequest::serializedRequest`: outside the engine in 4 of 4 runs, and in it also
  after an ordinary compiler had made each drawing pipeline first (3 of 3). So only `CaptureDescriptors` is used, with `metal-tt`.
- Archives for other types of GPU than `applegpu_g16g` were made and never run: **unvalidated**. A Mac whose type is not among
  the files compiles as before.

### D3D12 keeps no pipelines of its own (decided on 2026-12-24)

A patch that keeps them in an `ID3D12PipelineLibrary`, in a file for the next start, was written and not taken: it would save too
little. Looked at with the exported vault, 1920x1080 drawn and shown, native, on Windows 10 with an RTX A4500. Nothing was measured
with the library itself.

| Start | First picture after | Pipelines before it |
|---|---|---|
| Exported game, radiance mode, its first start | 9,179 ms (measured) | about 8 s (estimate: what is left after the parts below) |
| `aether run`, radiance mode, not the first start | 1,938 ms (measured) | 99, one after another: 945 ms (measured) |

The rest of the 1,938 ms: about 550 ms from the start of the process to the first pipeline, 217 ms for the BLASes, about 225
ms for textures, buffers and the picture. No shader is compiled in either, that is done in the build and the export. What
takes so long in a first start is most likely the driver, which translates DXIL for its GPU (concluded, not measured pipeline
by pipeline). In fast mode at 1280x720 the exported game took 3,276 ms the first time and 1,124 and 963 ms later (measured).

- **A first start gains nothing**: nothing has been kept yet, and shipping a library does not help, as D3D12 refuses one that comes
  from other hardware or an old driver [23].
- **A later start gains 0.95 s at most**, all that its pipelines took. That it is so little is most likely the work of a cache in
  NVIDIA's driver. It is about a tenth of the 9.2 s; the limit set for taking the patch was a fifth.

It would be worth another look on a driver without such a cache; no other one was tried. What can help a first start is making
pipelines on several threads behind the loading picture. That is not measured yet.

## Measured costs

Measured with `build/release/tests/rhi/rhi_bench`, without validation, on 2026-12-22 at 17:56. Four runs in a row; load average
2.8 to 2.9 (1 min), 5679 of 7168 MB swap in use. Each value is the range over the runs. GPU times are medians of passes with
three frames in flight, so the GPU runs at full clock.

| What | Cost |
|---|---|
| Dispatch of one group, GPU | 0.08 to 0.10 us; with a barrier after each 0.85 to 1.00 us |
| Recording `bind_block` + `dispatch`, CPU | 93 to 147 ns; with a barrier 197 to 322 ns |
| Each pass, for encoders of its own | 15 to 17 us |
| GPU timer per pass | 1 to 3 us |
| Smallest command list: begin, record, submit | 5 to 10 us CPU; 158 to 195 us until finished |
| BLAS, 200,000 triangles | build 4.9 ms, refit 1.4 ms |
| TLAS, 10,000 instances | build 0.52 ms, refit 0.11 ms, recording 0.08 ms CPU |
| `trace_closest`, 1M incoherent rays, 200,000 opaque triangles | 5.7 ms; `RayQuery` 5.9 ms (1.04x) |
| `trace_any`, same | 5.0 ms; `RayQuery` 6.1 ms (1.22x) |
| `trace_closest_alpha`, same with all triangles alpha-tested | 8.8 ms; `RayQuery` 17.4 ms (1.97x) |
| `trace_any_alpha`, same | 9.2 ms; `RayQuery` 16.6 ms (1.80x) |
| Compiling `trace.slang` | Slang 20 ms (first in the process 97 to 109), Metal 35 ms, cache hit 0.23 ms |

A frame of 40 passes therefore pays about 0.7 ms for pass boundaries: put small steps that belong together in one pass.

## Tests

`ctest -L gpu` in `tests/rhi` and `tests/shader`. Every RHI group runs twice: with API validation, and with shader
validation added (`-L shader-validation`), where any logged GPU error fails the test. One test writes out of bounds on
purpose to prove that this works. The asan and tsan presets pass both ways too, but they see only our CPU code: Metal, the
driver, Slang and the GPU are not instrumented. The group `misuse` has the calls that must fail with an error.

The tests of barriers around acceleration structures are weaker than they look. Each chain also runs with one barrier left out,
in one encoder and in several, to see whether that gives wrong hits. It does for the barrier between moving the geometry and the
build (shader or copy, build or refit), and for the one between a build and overwriting its geometry. It does not for those before
a trace, before a rebuild of what is being traced, and between a shader and a copy: this GPU gives the right hits without them, so
a passing test says nothing about these. Leaving out the one between two builds could hang the GPU and is only tried with
`AETHER_TEST_MISSING_BARRIERS`.

Images go to `tests/rhi/output/`. `rhi_bench` prints the costs above.
Slang comes from `.toolchain/slang`, `AETHER_SLANG_DIR` or a download; without any of them, configuring stops with a message.

## Known limits

- Metal: the synchronous `MTL4Compiler` calls return a freed `NSError` under API validation, so the backend uses the
  asynchronous ones. The system has 32 timestamp heaps in total, so a device shares one: 64 lists of up to 32 passes; a pass
  beyond that has `measured = false`. Heaps are never freed under shader validation, which crashes otherwise.
- Two threads that have the driver compile a program at the same moment corrupt the heap inside the driver, even with an
  `MTL4Compiler` each ("memory corruption of free block" below `ReflectionKey::initGPUCompilerSPIOptionsHash`). Measured without
  the engine on macOS 26.6.1: the process ends in 4 of 4 runs within a second, and in none of 4 when the threads take turns.
  Programs the system has cached do not show it, so it strikes on the first start. `compile_turn` in the backend is a lock for the
  whole process around every compilation, MetalFX included. Code outside the engine that compiles, such as a host the engine is
  a plug-in of, is not covered by it.
- Under shader validation, 5,000 lists that were recorded but never submitted do no harm, and after 10,000 all later work of the
  process fails with a GPU timeout, on every device. Without it, 100,000 did no harm.
- Nothing here uses `MTL4PipelineStageDynamicLinkingDescriptor`. Whoever needs it: under shader validation, the asynchronous
  calls free their own copy of it twice and the process ends (macOS 26.6.1, reproduced without the engine); the synchronous
  ones do not. Its `maxCallStackDepth` is for calls through function pointers only, so alpha tests do not need it.
- An event that nobody signals holds a Metal 4 queue for 4.00 s; then the work behind it runs, and Metal reports no error
  (measured on macOS 26.6.1 with one, two and four such waits). So a missing signal shows as a pause and perhaps a wrong
  picture, never as an error.
- Making a MetalFX scaler can stop the GPU. Twice on 2026-12-23 (macOS 26.6.1, debug, other GPU tests beside it) it reported a
  timeout 4.10 and 4.13 s after MetalFX had opened the neural engine for a new scaler. The system's log names two classic
  `_MTLCommandBuffer` as the cause, and the engine and its tests make none, so they are not ours. Why they do not end is **not
  known**. A classic command buffer that waits for an event nobody signals ends with the same error after 5.0 s (measured without
  the engine, 3 of 3), so such a wait could look like this; that it is one is not shown. The renderer keeps its last two
  scalers, each 70 to 81 MB at 1080p, so that going back to a size makes none. After a GPU that failed within ten seconds of
  making one, this process makes no more: new devices lack `Capability::temporal_upscaler`, our own upscaler draws, and
  whatever would have used MetalFX says so.
- MetalFX reads memory out of bounds with 48 uses in flight (none at 40), so more than 8 is an error.
- MetalFX throws under API validation while Metal's tracing flag for the whole system (`MTLTraceEnabled`) is on: it sends
  `globalTraceObjectID` to its encoder, which the validation layer's encoder does not have, and leaves that encoder open
  (measured on macOS 26.6.1, also without the engine; without validation nothing throws). What switches the flag on is a
  guess: it was on after a recording with Instruments had ended. `upscale` turns whatever MetalFX throws into an error of the
  list, and that upscaler cannot be used again. The tests add the missing method to the validation layer.
- MetalFX never frees a temporal scaler: it and its filter hold each other (`_M4FXTemporalScalingEffectBBR._filter`, a cycle that
  `leaks` shows; measured on macOS 27.3.1, M5 Max, with 60 lines that use nothing of the engine). Each kept 63 MB from 853x480 to
  1280x720, 77 with the pictures that it was given last. The Metal 3 class does the same, the spatial scaler does not. So a host
  that stopped and started, or changed its size, lost that much every time. A scaler that is given back lets go of its pictures, and
  the next one of the same kind in the process is that one. The list of them is weak, so a macOS that frees them leaves it empty.
  A size that was never used before still costs its memory until the process ends.
- A list that used a scaler and is dropped, not submitted, leaves MetalFX waiting for it: the next use hangs the GPU for 4 s and
  the device is lost (macOS 27.3.1, also without the engine; not when the tests ran under API validation). Such a scaler is not used again: the next
  `upscale` takes another. Of several lists that are recorded at once with one scaler, all have to be submitted or none.
- Creating a MetalFX upscaler takes 0.1 to 0.35 s of the CPU, so programs do it on another thread while pictures go on.
- An upscaler must be gone before the program's static objects go: MetalFX uses a framework that has static objects of its own,
  and destroying an upscaler after them ends the process ("mutex lock failed: Invalid argument"). So no static object may own one.
- No ASTC formats, multisampling, sparse resources, GPU-supplied draw counts or fragment-stage intersection functions.
- The backend holds one global lock per submit.

## Other backends: what is checked without them

`shader.portable` (no GPU, about 3 s) compiles every entry point under `shaders/` and `tests/` with Slang for Vulkan, as SPIR-V that
Khronos' validator accepts, and for D3D12, as HLSL text. **Compiling is not running: Vulkan and D3D12 stay unvalidated.** This
test has no DXC, and Slang's success says less there: for a pointer it writes `Ptr<uint, ...>`, which is no HLSL. The test
also fails if

- a structure in a buffer lies differently than on Metal and in C++. For SPIR-V that takes Slang's option for scalar layout and the
  feature `scalarBlockLayout`; with Vulkan's default packing `Material` in `gbuffer.slang` has 320 bytes instead of 304;
- a `DescriptorHandle` is read without `nonuniform()`. Threads of one group may hit different materials. Metal does not care, but on
  the others the result is undefined [1, 2]. It is one word where the handle is read;
- an engine shader needs a SPIR-V capability that is not on the test's list, or one of the known exceptions passes.

Shaders for these targets are compiled with `AETHER_NO_POINTERS=1`, which hides `aether_alpha_accept`: Slang stops with an internal
error at an exported function with a pointer, called or not.

## Mapping to D3D12 (unvalidated)

From Microsoft's documentation, read 2026-12-22 and 2026-12-24. The backend in `src/d3d12/` runs on one PC (RTX A4500, driver 565.90,
Agility SDK 1.621.0, DXC 1.10.2611, Slang 2026.24.2). Measured there on 2026-12-24, **without the debug layer**, which is not installed
there: the groups conformance, sync, resources and raytracing of `rhi_tests` have no failure; the 37 groups of `render_tests`,
`realtime_tests` and `reflections_tests` run, with two cases that are at their limits (`docs/backlog.md`, known faults); and stills of three scenes in
radiance mode at 1920x1080 are close to the Mac's. It stays unvalidated until the tests have run with the layer. A real loss of the device, other
PCs and other makers' GPUs were never tried.

- **Bindless.** `ResourceDescriptorHeap[index]` needs shader model 6.6, resource binding tier 3 and a root signature flag [1].
  Slang lowers `DescriptorHandle` to a `uint2` of heap indices, 8 bytes like our `Descriptor` [2]. Slang does not list HLSL
  as a target for pointers [2], so `uint*` and buffer addresses would become heap indices. A view of a structured buffer holds the
  size of its elements, which Metal's address does not. `buffer_descriptor` therefore takes a `stride`, and compares it on every
  backend with `BufferDesc::element_size`: whoever puts a descriptor into memory or into a `DescriptorHandle` gives one of the two.
- **Blocks.** Slang takes the resource fields out of a block and gives each a slot, on Vulkan too, so the constants behind them move.
  `bind_block` keeps its form. A program for D3D12 has a second place for every number and resource of a block, nested ones too
  (`ShaderField::native`: an offset in the constant buffer, or a register), and the backend copies the numbers and writes the
  descriptors by that list. `check_block` goes on comparing with the C++ layout, `MetalArgumentBufferTier2`. Metal's programs have
  empty lists, and nothing of them in a package.
- **Draw parameters.** `SV_VertexID` and `SV_InstanceID` leave out the start values. Reading those, as `gbuffer.slang` and
  `shadow_map.slang` do, needs shader model 6.8 and the `ExtendedCommandInfo` capability [4]. On Metal, `SV_VertexID` includes
  `first_vertex`.
- **Indirect.** All indirect commands go through `ExecuteIndirect` with a command signature, also without a count buffer [5].
  Our argument structs have the layout of `D3D12_DRAW_INDEXED_ARGUMENTS` and its relatives [6].
- **Binding.** One root signature for each program, made from its reflection. A block becomes a constant buffer by address, a table
  of views and a table of samplers; a buffer or an acceleration structure goes by its address alone. `bind_buffer` on a block works
  only if the block is numbers that HLSL lays out as C++ does, and is an error otherwise.
- **Descriptors.** A `Descriptor` is a place in the one heap that shaders see: 131,072 for views that are kept, and 128 chunks of 1024
  for the tables of blocks, which go back when their list has finished. An empty `Descriptor` leads to a view of nothing.
- **Barriers.** Enhanced barriers are optional for drivers (`EnhancedBarriersSupported`) [7]. `barrier(before, after)` maps to
  a global barrier, which covers buffers but changes no texture layout; textures need texture barriers. Compute queues lack the
  render target, depth-stencil and resolve layouts [8]. A texture that comes from `Use::none` is discarded in its barrier. `activate`
  makes two barriers in turn, as one that discards must not run beside one that still writes the same memory out [8]. After a depth
  target it is an error with every backend: D3D12 has no global barrier for that. Which global barriers it refuses, and the whole
  list with them, is not documented; `tests/rhi/barrier_rules_win32.cpp` has what was measured on Agility SDK 1.621.0, driver 565.90.
- **Memory.** Each object has memory of its own (committed resources), so that it can be evicted alone. D3D12 Memory Allocator is not
  used: heaps and placed textures are ours to order already.
- **A lost device.** A thread waits for the fences. When D3D12 reports the device removed, the reason has what its own records say of
  the command that ran and the address that failed; these records are on only with `AETHER_D3D12_DEBUG`.
- **Looking for errors.** `AETHER_D3D12_DEBUG=1` turns the debug layer on, `=2` GPU validation too. Both write to the standard error
  output, as `D3D12 ERROR:` and `D3D12 warning:`, and a test that sees the first one fails.
- **Taking times.** Take them from long captures (600 pictures, of which every eighth is measured), never from the default 32. A card at
  rest needs a quarter of a second to wake. Measured on the RTX A4500 with the village in fast mode: after 6 s of rest it ran at about
  1035 MHz with its memory at 810 MHz, and reached 1830 and 8000 MHz 0.21 to 0.25 s after the capture began. Short captures begun
  then took 7.7 and 9.3 ms a picture; the same capture straight after another took 1.6 ms.
- **Ray tracing.** An inline ray runs no other shader. `trace_tested` in `aether.trace_alpha` is therefore a `RayQuery` loop that
  commits non-opaque candidates itself [9], and `rt_closest` and `rt_any` use it on every target but Metal.
  By default a ray may be told of the same triangle twice, and `light_through`, which multiplies, then counts one pane as two. On the
  RTX A4500 that came to 11 repeats for 100 small triangles met, 4 for long thin ones, none for large ones. Geometry that is not opaque
  is therefore built with `NO_DUPLICATE_ANYHIT_INVOCATION`: no repeats there since, and the same triangles met. Microsoft describes the
  flag for any-hit shaders and does not say that it holds for inline rays [22], so other cards have to show it: "a ray is told of each
  triangle once" in `tests/rhi/raytracing_test.cpp` counts.
- **Rounding.** What is stored in a half float is cut off, not rounded to the nearest [14]. The M4 does the same in textures, but not in
  `f32tof16`, which rounds there and cuts off here (32 and 0 of 64 values between two steps go up). Something that adds up what it
  stored would lose light by that; ours rounds by chance before it stores (`round_to_half`). Rounding to 8 bits may be off by 0.1 of a
  step [14], so a dithered picture may differ by 2 of 255 from the exact one, not by 1.
- **Swapchain.** A flip-model swapchain with a frame latency waitable object [15] takes the place of the display link: `acquire` waits
  until DXGI takes another picture. `frame_latency` is how many it takes ahead. `max_fps` keeps each picture for whole refreshes. A new
  size or format waits for the GPU, because DXGI wants all its images back. `present_timings` asks DXGI for the picture that was shown
  last, so one that was followed before anyone asked has no time, though it was shown. Differences: no `hdr` yet (an error), and with
  `rgba16_float` on a display in HDR mode 1 is 80 nits and not the user's SDR white [21].
- **Upscaling.** MetalFX would be another upscaler behind the same capability.
- **Which PCs have it.** The backend asks for feature level 12_2, shader model 6.8 and enhanced barriers, and names what is missing.
  - The Agility SDK, which brings its own D3D12 beside the game, needs Windows 10 1909 (revision .1350 or later), or 2004 and 20H2
    (.789), or anything newer [17]. Steam's survey of October 2026 has 21.1 % on Windows 10 and 72.5 % on 11 [18].
  - Shader model 6.8 came with Agility SDK 1.613 in March 2024, with drivers from AMD and NVIDIA on that day [19]. For Intel no
    first version was found. An older driver on the same GPU lacks it. Of 6.8 we need only `SV_StartInstanceLocation`, which every
    device of feature level 12_2 has with it [4]. If it shuts out too many: a root constant for the start values, which
    `ExecuteIndirect` can set for each draw, and 6.6 is enough. Not written.
  - Enhanced barriers came in November 2022 with Agility SDK 1.608; NVIDIA has them since driver 526.98 [20]. Drivers may still
    leave them out [7]. Doing without them means resource states, a second way of tracking. Not written.
- **Limits already enforced:** copies with rows aligned to 256 bytes at offsets aligned to 512, 65535 groups per dimension [10],
  2^22 mesh groups in total [11], 24-bit instance ids and 3x4 row-major transforms [12], vertices of up to 2048 bytes [10],
  no vertex, fragment or attachment uses on the compute queue [8], no reads of a texture in a layout for writes [8], nothing
  but copies into readback memory and nothing at all into upload memory [16], and boxes at offsets and strides that are multiples of
  8 [9].

[1]: https://microsoft.github.io/DirectX-Specs/d3d/HLSL_SM_6_6_DynamicResources.html
[2]: https://docs.shader-slang.org/en/latest/external/slang/docs/user-guide/03-convenience-features.html
[3]: https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-packing-rules
[4]: https://github.com/microsoft/hlsl-specs/blob/main/proposals/0015-extended-command-info.md
[5]: https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-executeindirect
[6]: https://learn.microsoft.com/en-us/windows/win32/direct3d12/indirect-drawing
[7]: https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options12
[8]: https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html
[9]: https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html
[10]: https://learn.microsoft.com/en-us/windows/win32/direct3d12/constants
[11]: https://microsoft.github.io/DirectX-Specs/d3d/MeshShader.html
[12]: https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_raytracing_instance_desc
[13]: https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options8
[14]: https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm (19.5.2, 3.2.2, 3.2.3.6, 3.2.3.7)
[15]: https://learn.microsoft.com/en-us/windows/uwp/gaming/reduce-latency-with-dxgi-1-3-swap-chains
[16]: https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_heap_type
[17]: https://devblogs.microsoft.com/directx/gettingstarted-dx12agility/
[18]: https://wccftech.com/october-2026-steam-hardware-survey-1
[19]: https://devblogs.microsoft.com/directx/agility-sdk-1-613-0/
[20]: https://devblogs.microsoft.com/directx/agility-sdk-1-608-0/
[21]: https://learn.microsoft.com/en-us/windows/win32/direct3darticles/high-dynamic-range
[22]: https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_raytracing_geometry_flags
[23]: https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device1-createpipelinelibrary
[M1]: https://developer.apple.com/documentation/quartzcore/cametaldisplaylink
[M2]: https://developer.apple.com/documentation/quartzcore/cametaldisplaylink/preferredframelatency
