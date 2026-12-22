# Metal ray-tracing spike: rays per millisecond on the M4 GPU

Date: 2026-12-22. Machine: Mac mini (Mac16,10), Apple M4, 16 GB, macOS 26.6.1, Xcode 27.0, MSL 3.2.
Code: `spikes/metal-rt/`. Raw data: `spikes/metal-rt/results/`.

Labels: **[M]** measured here, **[S]** sourced with a URL, **[I]** inference or arithmetic from measured values.

## Answer

- **[M]** With the `intersector` API and alpha testing on, the M4 traces cosine-distributed diffuse rays at about
  **707,000 rays/ms in the furnished interior** and **257,000 rays/ms in the foliage-heavy outdoor scene**.
  Shadow rays run at 1,183,000 and 559,000 rays/ms, and AO rays at 1,391,000 and 554,000.
- **[I]** In 4 ms at 720p that is about 3.1 diffuse rays per pixel indoors and 1.1 outdoors, for tracing only.
- **[M]** A one-bounce GI sample that also fetches the hit material and traces a shadow ray from the hit costs
  **2.5 ms per 720p frame indoors and 4.8 ms outdoors** at one sample per pixel. **[I]** 4 ms buys 1.6 and 0.8 of these.
- **[M]** Use the `intersector` API for alpha-tested geometry. `intersection_query` took 1.6 to 2.2 times as long indoors
  and 3.1 to 5.5 times as long outdoors. For fully opaque rays the two are within about 1%.
- **[M]** These rates hold when the GPU is busy for most of the frame. With only one short trace per 16.7 ms, the same
  work took 1.4 to 1.8 times as long.
- **[I]** Per-pixel multi-ray GI does not fit a 60 FPS outdoor scene. Plan for at most one ray per pixel, or fewer
  through probes, and cache lighting at hits so the second ray is not needed.

## Commands

```sh
cd spikes/metal-rt          # run.sh builds with CMake and Ninja and takes tools/heavy.sh itself
./run.sh results.json --verify --images --trace --rounds 6
./run.sh results-pacing-accel.json --pacing --accel --rounds 6
./run.sh results-repeat.json --trace --accel --rounds 3      # independent repeat
./report.py results/results.json results/results-pacing-accel.json results/results-repeat.json
build/metal-rt --info       # device and feature checks only
```

`run.sh` also writes `*.environment.txt`: load, top processes and background GPU use before and after each run.

## Device and features [M]

| Check | Result |
|---|---|
| Device | Apple M4 |
| GPU families | Apple1 to Apple9, Metal3, Metal4 |
| Ray tracing in compute, and from render stages | yes, yes |
| MetalFX temporal scaler | supported; 1280x720 to 1920x1080 object created |
| MetalFX denoised temporal scaler | supported; 1280x720 to 1920x1080 object created |

The scalers were created but not run, so their cost and quality are unknown.

## Method

- Rays come from a buffer (32 bytes each) and results go to a buffer (8 bytes each). Ray generation is not timed.
  The CPU reads every result buffer after each configuration.
- Time is `GPUEndTime - GPUStartTime`. Each sample is one command buffer holding enough repeats of the dispatch to last
  about 8 ms, divided by the repeat count. **p95 is therefore over ~8 ms averages**, which hides short spikes.
- 294 configurations, 6 rounds, 12 samples per round (72 per value) after 4 warm-up command buffers. The order is
  shuffled each round, and each round uses new random rays.
- A fixed sentinel workload ran every 20 configurations.
- Unless stated: `intersector`, alpha testing on (Cornell has no alpha geometry and is forced opaque), compacted BLAS
  with default build flags, 8x8 threadgroups.
- "Active rays" excludes sky pixels, which have nothing to bounce from. Rates use active rays only.
- Every triangle carries 20 bytes of Metal primitive data (UVs, material, normal), used by alpha tests and hit shading.

### Scenes

| Scene | Meshes | Instances | Unique tris | Instanced tris | Alpha tris | BLAS MB (uncompacted) | TLAS MB |
|---|---|---|---|---|---|---|---|
| cornell | 3 | 3 | 36 | 36 | 0 | 0.00 (0.01) | 0.001 |
| interior | 16 | 726 | 33,040 | 189,352 | 5,040 | 3.27 (5.85) | 0.157 |
| outdoor | 9 | 9,598 | 164,490 | 3,533,278 | 2,674,400 | 15.91 (29.65) | 2.077 |

BLAS sizes include the primitive data. AO radius: 0.25 m, 0.5 m and 1 m. Images: `results/cornell.png`,
`interior.png`, `outdoor.png` (1280x720, 256 samples per pixel, direct light plus one bounce). I inspected all three:
geometry, shadows, leaf and grass cut-outs are correct. The isolated bright pixels indoors are sampling noise from
bounce points very close to the lights.

## Correctness [M]

- **CPU reference:** a separate double-precision tracer checked 163,840 rays over 40 combinations of scene, workload and
  alpha mode. Results: 1 hit/miss difference, 0 distance errors above 0.1%, and 35 rays that hit a different triangle at
  the same distance (27 of them in one Cornell probe case, where surfaces and shared edges tie).
- **CPU tracer itself:** 2,784 rays matched a brute-force test of every triangle.
- **API agreement:** `intersector` and `intersection_query` gave identical results for all 35.2 million rays compared.
- An earlier probe layout put Cornell probes exactly on top of a box and produced 5 hit/miss and 49 distance differences.
  Moving the probes off that plane removed them.

## Trace rates [M]

| Scene | Res | Workload | Active rays | Median ms | p95 ms | Krays/ms median | Krays/ms p95 |
|---|---|---|---|---|---|---|---|
| cornell | 720p | primary | 921,600 | 0.61 | 0.78 | 1,523 | 1,189 |
| cornell | 720p | diffuse | 921,600 | 0.78 | 0.94 | 1,187 | 978 |
| cornell | 720p | reflect_r0.1 | 921,600 | 0.57 | 0.57 | 1,626 | 1,611 |
| cornell | 720p | reflect_r0.4 | 921,600 | 0.68 | 0.85 | 1,347 | 1,090 |
| cornell | 720p | shadow | 921,600 | 0.60 | 0.60 | 1,545 | 1,536 |
| cornell | 720p | ao | 921,600 | 0.45 | 0.53 | 2,027 | 1,735 |
| cornell | 1080p | primary | 2,073,600 | 1.36 | 1.73 | 1,524 | 1,197 |
| cornell | 1080p | diffuse | 2,073,600 | 1.77 | 2.09 | 1,172 | 994 |
| cornell | 1080p | reflect_r0.1 | 2,073,600 | 1.29 | 1.37 | 1,612 | 1,509 |
| cornell | 1080p | reflect_r0.4 | 2,073,600 | 1.56 | 1.61 | 1,328 | 1,290 |
| cornell | 1080p | shadow | 2,073,600 | 1.34 | 1.35 | 1,545 | 1,539 |
| cornell | 1080p | ao | 2,073,600 | 1.03 | 1.30 | 2,015 | 1,598 |
| interior | 720p | primary | 921,600 | 0.88 | 1.07 | 1,042 | 859 |
| interior | 720p | diffuse | 921,600 | 1.30 | 1.41 | 708 | 654 |
| interior | 720p | reflect_r0.1 | 921,600 | 1.09 | 1.51 | 845 | 610 |
| interior | 720p | reflect_r0.4 | 921,600 | 1.28 | 1.30 | 722 | 709 |
| interior | 720p | shadow | 921,600 | 0.78 | 0.80 | 1,183 | 1,148 |
| interior | 720p | ao | 921,600 | 0.66 | 0.84 | 1,391 | 1,100 |
| interior | 1080p | primary | 2,073,600 | 1.93 | 2.38 | 1,075 | 871 |
| interior | 1080p | diffuse | 2,073,600 | 2.90 | 3.51 | 716 | 591 |
| interior | 1080p | reflect_r0.1 | 2,073,600 | 2.35 | 2.82 | 883 | 736 |
| interior | 1080p | reflect_r0.4 | 2,073,600 | 2.83 | 3.55 | 733 | 584 |
| interior | 1080p | shadow | 2,073,600 | 1.73 | 2.06 | 1,197 | 1,006 |
| interior | 1080p | ao | 2,073,600 | 1.47 | 1.90 | 1,413 | 1,091 |
| outdoor | 720p | primary | 921,600 | 2.37 | 2.50 | 389 | 369 |
| outdoor | 720p | diffuse | 785,277 | 3.05 | 3.64 | 257 | 216 |
| outdoor | 720p | reflect_r0.1 | 785,277 | 2.91 | 3.52 | 270 | 223 |
| outdoor | 720p | reflect_r0.4 | 785,277 | 3.19 | 3.22 | 246 | 244 |
| outdoor | 720p | shadow | 785,277 | 1.41 | 1.41 | 559 | 556 |
| outdoor | 720p | ao | 785,277 | 1.42 | 1.84 | 554 | 428 |
| outdoor | 1080p | primary | 2,073,600 | 5.16 | 6.46 | 402 | 321 |
| outdoor | 1080p | diffuse | 1,766,848 | 6.65 | 7.55 | 266 | 234 |
| outdoor | 1080p | reflect_r0.1 | 1,766,848 | 6.30 | 6.63 | 281 | 267 |
| outdoor | 1080p | reflect_r0.4 | 1,766,848 | 6.90 | 7.89 | 256 | 224 |
| outdoor | 1080p | shadow | 1,766,848 | 3.08 | 3.10 | 574 | 570 |
| outdoor | 1080p | ao | 1,766,848 | 3.15 | 3.90 | 560 | 453 |

- Rates at 1080p are 1 to 5% higher than at 720p in the two alpha-tested scenes, so cost scales with ray count.
- Reading rays and writing hits without tracing takes 0.38 ms at 720p and 0.86 ms at 1080p, and that is included above.
  **[I]** It is a large share of the fastest cases, so Cornell figures are partly memory-limited. An engine that keeps
  rays in registers may do better, but by how much was not measured.

### GI sample with hit shading [M]

Ray generated in the kernel, hit normal and material fetched, then one shadow ray from the hit.

| Scene | Res | API | Alpha | Rays | median | p95 | Krays/ms |
|---|---|---|---|---|---|---|---|
| cornell | 720 | intersector | forced_opaque | 1,540,719 | 1.54 | 1.86 | 1,001 |
| cornell | 1080 | intersector | forced_opaque | 3,466,031 | 3.49 | 4.32 | 993 |
| interior | 720 | intersector | alpha_test | 1,707,423 | 2.51 | 3.09 | 681 |
| interior | 1080 | intersector | alpha_test | 3,842,714 | 5.58 | 6.85 | 689 |
| outdoor | 720 | intersector | alpha_test | 1,085,691 | 4.77 | 5.61 | 228 |
| outdoor | 1080 | intersector | alpha_test | 2,442,478 | 10.48 | 10.67 | 233 |

## API and alpha testing [M]

720p, ms. I = `intersector` with an intersection function, Q = `intersection_query`. "Accept-all" reports each alpha
candidate to the shader but always accepts it, so it hits the same triangles as opaque.

| Scene | Workload | opaque I | opaque Q | accept-all I | accept-all Q | alpha I | alpha Q | Q/I alpha |
|---|---|---|---|---|---|---|---|---|
| interior | primary | 0.84 | 0.84 | 0.84 | 1.17 | 0.88 | 1.42 | 1.6x |
| interior | diffuse | 1.17 | 1.18 | 1.20 | 2.19 | 1.30 | 2.86 | 2.2x |
| interior | reflect_r0.1 | 0.99 | 0.99 | 1.00 | 1.68 | 1.09 | 2.24 | 2.1x |
| interior | reflect_r0.4 | 1.15 | 1.16 | 1.18 | 2.11 | 1.28 | 2.83 | 2.2x |
| interior | shadow | 0.74 | 0.75 | 0.75 | 0.99 | 0.78 | 1.26 | 1.6x |
| interior | ao | 0.63 | 0.64 | 0.64 | 0.85 | 0.66 | 1.05 | 1.6x |
| outdoor | primary | 1.45 | 1.47 | 1.48 | 3.73 | 2.37 | 11.14 | 4.7x |
| outdoor | diffuse | 2.00 | 2.02 | 2.03 | 7.67 | 3.05 | 16.13 | 5.3x |
| outdoor | reflect_r0.1 | 1.89 | 1.90 | 1.93 | 7.10 | 2.91 | 15.85 | 5.5x |
| outdoor | reflect_r0.4 | 2.06 | 2.07 | 2.09 | 8.15 | 3.19 | 17.50 | 5.5x |
| outdoor | shadow | 1.14 | 1.15 | 1.16 | 2.22 | 1.41 | 4.33 | 3.1x |
| outdoor | ao | 1.13 | 1.13 | 1.15 | 2.24 | 1.42 | 5.09 | 3.6x |

- Alpha testing with the intersector costs 5 to 11% indoors (3% of triangles are alpha-tested) and 23 to 63% outdoors.
  Part of the outdoor cost is that rays pass through leaf gaps and travel further: mean diffuse hit distance rises
  from 1.5 m to 3.4 m.
- Outdoor rays meet 1.2 to 3.9 alpha candidates on average and up to 79 in these workloads.
- **[S]** This agrees with Apple's advice to prefer the intersector because the query API "increases the amount of ray
  trace scratch memory that must be read and written, as well as disables the reorder stage"
  ([Explore GPU advancements in M3 and A17 Pro](https://developer.apple.com/videos/play/tech-talks/111375/)).
- The accept-all intersector function is trivial, and the driver may have simplified it. Do not read its near-zero cost
  as the price of calling a real function.

## Ray order and coherence [M]

720p, `intersector`. Rows with the same ray type trace **the same rays in a different order**. Different ray types are
different ray sets, so their rates also reflect ray length and position.

| Rays | Order | Cornell ms (Krays/ms) | Interior ms (Krays/ms) | Outdoor ms (Krays/ms) |
|---|---|---|---|---|
| diffuse | natural | 0.78 (1,187) | 1.30 (707) | 3.05 (257) |
| diffuse | shuffled | 0.81 (1,142) | 1.43 (646) | 3.61 (217) |
| diffuse_same_random_per_8x8 | natural | 0.59 (1,562) | 1.00 (924) | 2.38 (330) |
| screen_probe_8x8oct | natural | 0.72 (1,272) | 1.29 (717) | 2.95 (266) |
| screen_probe_8x8oct | direction_major | 0.59 (1,566) | 1.14 (805) | 2.95 (267) |
| screen_probe_8x8oct | shuffled | 0.79 (1,160) | 1.43 (644) | 3.66 (215) |
| world_probe_16x16oct | natural | 0.63 (1,461) | 1.04 (889) | 3.08 (300) |
| world_probe_16x16oct | direction_major | 0.64 (1,440) | 1.07 (865) | 3.63 (254) |
| world_probe_16x16oct | shuffled | 0.75 (1,223) | 1.21 (759) | 4.03 (229) |
| primary | natural | 0.61 (1,519) | 0.88 (1,044) | 2.37 (389) |
| primary | shuffled | 0.76 (1,211) | 1.34 (690) | 3.72 (248) |

- Fully shuffling the rays slows diffuse by 9% indoors and 18% outdoors, screen probes by 11 and 24%, world probes by 17
  and 31%, and primary by 51 and 57%.
- Octahedral order per screen probe is about the same speed as per-pixel diffuse rays (717 against 707 Krays/ms indoors).
  The probe layout alone is not a speed-up. Its value is needing fewer rays.
- Grouping screen-probe rays by direction instead of by probe cuts time by 11% indoors and does nothing outdoors. For world
  probes it is slower, by 3% indoors and 18% outdoors.
- Sharing one random number per 8x8 tile cuts time by 22 to 24%, but gives correlated noise that a denoiser must handle.
- **[I]** The hardware tolerates incoherent diffuse rays well, so sorting them has limited room to pay for itself. No sorting
  pass was tested.
- Threadgroup shapes from 8x4 to 32x32 and 64x1 changed diffuse time by under 2%.

## Clock and frame pacing [M]

One measured dispatch per command buffer at 720p. "Filler" is other tracing placed just before it in the same frame.

| Scene | Workload | Mode | median | p95 |
| --- | --- | --- | --- | --- |
| interior | diffuse | back_to_back | 1.32 | 1.52 |
| interior | diffuse | paced_60hz_idle | 2.25 | 2.70 |
| interior | diffuse | paced_60hz_plus_4ms_filler | 1.96 | 2.60 |
| interior | diffuse | paced_60hz_plus_9ms_filler | 1.32 | 1.41 |
| interior | shadow | back_to_back | 0.79 | 1.03 |
| interior | shadow | paced_60hz_idle | 1.40 | 1.69 |
| interior | shadow | paced_60hz_plus_4ms_filler | 1.16 | 1.56 |
| interior | shadow | paced_60hz_plus_9ms_filler | 0.84 | 0.96 |
| interior | ao | back_to_back | 0.87 | 1.11 |
| interior | ao | paced_60hz_idle | 1.25 | 1.53 |
| interior | ao | paced_60hz_plus_4ms_filler | 0.98 | 1.34 |
| interior | ao | paced_60hz_plus_9ms_filler | 0.78 | 1.10 |
| outdoor | diffuse | back_to_back | 3.09 | 4.59 |
| outdoor | diffuse | paced_60hz_idle | 4.89 | 6.72 |
| outdoor | diffuse | paced_60hz_plus_4ms_filler | 4.52 | 5.57 |
| outdoor | diffuse | paced_60hz_plus_9ms_filler | 3.08 | 3.11 |
| outdoor | shadow | back_to_back | 1.41 | 1.64 |
| outdoor | shadow | paced_60hz_idle | 2.28 | 2.87 |
| outdoor | shadow | paced_60hz_plus_4ms_filler | 2.11 | 2.78 |
| outdoor | shadow | paced_60hz_plus_9ms_filler | 1.41 | 1.73 |
| outdoor | ao | back_to_back | 1.44 | 1.53 |
| outdoor | ao | paced_60hz_idle | 2.24 | 2.91 |
| outdoor | ao | paced_60hz_plus_4ms_filler | 2.12 | 3.74 |
| outdoor | ao | paced_60hz_plus_9ms_filler | 1.43 | 1.91 |

**[I]** The likely cause is GPU clock scaling. The clock itself was not read, because `powermetrics` needs root. Two
consequences: use the sustained rates for budgets only when the frame keeps the GPU busy, and never profile one pass alone in a
mostly idle frame. Lightly loaded frames will show passes as slower than they would be in a full frame.

## Acceleration structures [M]

BLAS sizes: allocated is the build size, compacted is after compaction. "+primdata" adds the 20-byte primitive data.

| Op | Shape | Usage | median ms | p95 ms | alloc MB | compacted MB | B/tri | build scratch MB |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| blas_build | sphere_1k | default | 0.174 | 0.177 | 0.112 | 0.055 | 52 | 0.063 |
| blas_compact_copy | sphere_1k | default | 0.016 | 0.018 | 0.112 | 0.055 | 52 | 0.063 |
| blas_build | sphere_1k | prefer_fast_build | 0.154 | 0.155 | 0.112 | 0.055 | 52 | 0.063 |
| blas_build | sphere_1k | refit | 0.154 | 0.155 | 0.113 | 0.056 | 53 | 0.063 |
| blas_refit | sphere_1k | refit | 0.073 | 0.073 | 0.113 | 0.056 | 53 | 0.063 |
| blas_build | sphere_1k | prefer_fast_intersection | 0.218 | 0.251 | 0.112 | 0.055 | 52 | 0.063 |
| blas_build | sphere_1k | default+primdata | 0.180 | 0.182 | 0.188 | 0.108 | 102 | 0.063 |
| blas_compact_copy | sphere_1k | default+primdata | 0.015 | 0.018 | 0.188 | 0.108 | 102 | 0.063 |
| blas_build | sphere_10k | default | 0.559 | 0.562 | 1.067 | 0.503 | 50 | 0.618 |
| blas_compact_copy | sphere_10k | default | 0.016 | 0.018 | 1.067 | 0.503 | 50 | 0.618 |
| blas_build | sphere_10k | prefer_fast_build | 0.440 | 0.441 | 1.067 | 0.503 | 50 | 0.618 |
| blas_build | sphere_10k | refit | 0.492 | 0.494 | 1.072 | 0.510 | 50 | 0.618 |
| blas_refit | sphere_10k | refit | 0.284 | 0.285 | 1.072 | 0.510 | 50 | 0.618 |
| blas_build | sphere_10k | prefer_fast_intersection | 0.696 | 0.762 | 1.067 | 0.500 | 49 | 0.618 |
| blas_build | sphere_10k | default+primdata | 0.590 | 0.593 | 1.787 | 1.005 | 99 | 0.618 |
| blas_compact_copy | sphere_10k | default+primdata | 0.018 | 0.020 | 1.787 | 1.005 | 99 | 0.618 |
| blas_build | sphere_100k | default | 1.990 | 2.515 | 10.976 | 4.805 | 48 | 6.203 |
| blas_compact_copy | sphere_100k | default | 0.122 | 0.134 | 10.976 | 4.805 | 48 | 6.203 |
| blas_build | sphere_100k | prefer_fast_build | 1.532 | 1.634 | 10.976 | 4.901 | 49 | 6.203 |
| blas_build | sphere_100k | refit | 1.573 | 1.585 | 11.039 | 4.906 | 49 | 6.203 |
| blas_refit | sphere_100k | refit | 0.446 | 0.496 | 11.039 | 4.906 | 49 | 6.203 |
| blas_build | sphere_100k | prefer_fast_intersection | 2.215 | 2.250 | 10.976 | 4.784 | 48 | 6.203 |
| blas_build | sphere_100k | default+primdata | 2.299 | 2.677 | 18.141 | 9.736 | 97 | 6.203 |
| blas_compact_copy | sphere_100k | default+primdata | 1.181 | 1.261 | 18.141 | 9.736 | 97 | 6.203 |
| blas_build | sphere_500k | default | 9.974 | 10.163 | 54.517 | 23.811 | 48 | 30.790 |
| blas_compact_copy | sphere_500k | default | 0.579 | 0.591 | 54.517 | 23.811 | 48 | 30.790 |
| blas_build | sphere_500k | prefer_fast_build | 7.673 | 9.023 | 54.517 | 24.302 | 49 | 30.790 |
| blas_build | sphere_500k | refit | 7.804 | 8.410 | 54.788 | 24.278 | 49 | 30.790 |
| blas_refit | sphere_500k | refit | 1.715 | 2.067 | 54.788 | 24.278 | 49 | 30.790 |
| blas_build | sphere_500k | prefer_fast_intersection | 10.967 | 12.328 | 54.517 | 23.700 | 47 | 30.790 |
| blas_build | sphere_500k | default+primdata | 11.333 | 11.651 | 90.257 | 48.401 | 97 | 30.790 |
| blas_compact_copy | sphere_500k | default+primdata | 5.912 | 6.027 | 90.257 | 48.401 | 97 | 30.790 |
| blas_build | tree_mostly_alpha | default | 0.666 | 0.754 | 1.185 | 0.548 | 49 | 0.686 |
| blas_compact_copy | tree_mostly_alpha | default | 0.016 | 0.032 | 1.185 | 0.548 | 49 | 0.686 |
| blas_build | tree_mostly_alpha | prefer_fast_build | 0.519 | 0.522 | 1.185 | 0.548 | 49 | 0.686 |
| blas_build | tree_mostly_alpha | refit | 0.567 | 0.671 | 1.190 | 0.550 | 49 | 0.686 |
| blas_refit | tree_mostly_alpha | refit | 0.299 | 0.300 | 1.190 | 0.550 | 49 | 0.686 |
| blas_build | tree_mostly_alpha | prefer_fast_intersection | 0.786 | 0.913 | 1.185 | 0.548 | 49 | 0.686 |
| blas_build | tree_mostly_alpha | default+primdata | 0.702 | 0.705 | 1.985 | 1.105 | 99 | 0.686 |
| blas_compact_copy | tree_mostly_alpha | default+primdata | 0.019 | 0.021 | 1.985 | 1.105 | 99 | 0.686 |

- 64 separate 10k-triangle meshes in one encoder: 6.5 ms to rebuild (fast build), 3.0 ms to refit.
  **[I]** That is about 98 and 215 million triangles/s, or 0.10 and 0.05 ms per character-sized mesh.
- Compaction saves 51 to 56% without primitive data and 43 to 46% with it.
- Primitive data doubles compacted size, from about 48 to 97 bytes per triangle for a 20-byte payload. It also makes the
  compaction copy of large meshes about 10 times slower. I do not have an explanation for either. **[I]** Consider it
  only for alpha-tested geometry, and fetch opaque attributes from ordinary buffers. That alternative was not timed.

| Op | Shape | Usage | median ms | p95 ms | alloc MB | build scratch MB |
| --- | --- | --- | --- | --- | --- | --- |
| tlas_build | instances_100 | default | 0.074 | 0.074 | 0.022 | 0.004 |
| tlas_build | instances_100 | prefer_fast_build | 0.067 | 0.068 | 0.022 | 0.004 |
| tlas_build | instances_100 | refit | 0.074 | 0.074 | 0.022 | 0.004 |
| tlas_refit | instances_100 | refit | 0.021 | 0.023 | 0.022 | 0.004 |
| tlas_build | instances_100 | prefer_fast_intersection | 0.148 | 0.151 | 0.022 | 0.007 |
| tlas_build | instances_1000 | default | 0.128 | 0.138 | 0.217 | 0.042 |
| tlas_build | instances_1000 | prefer_fast_build | 0.109 | 0.109 | 0.217 | 0.042 |
| tlas_build | instances_1000 | refit | 0.128 | 0.157 | 0.218 | 0.042 |
| tlas_refit | instances_1000 | refit | 0.033 | 0.033 | 0.218 | 0.042 |
| tlas_build | instances_1000 | prefer_fast_intersection | 0.297 | 0.300 | 0.217 | 0.060 |
| tlas_build | instances_10000 | default | 0.623 | 0.626 | 2.164 | 0.433 |
| tlas_build | instances_10000 | prefer_fast_build | 0.544 | 0.552 | 2.164 | 0.433 |
| tlas_build | instances_10000 | refit | 0.622 | 0.627 | 2.172 | 0.433 |
| tlas_refit | instances_10000 | refit | 0.129 | 0.132 | 2.172 | 0.433 |
| tlas_build | instances_10000 | prefer_fast_intersection | 0.833 | 0.840 | 2.164 | 0.457 |

- Full TLAS rebuild every frame is affordable: 0.07, 0.11 and 0.54 ms for 100, 1,000 and 10,000 instances with fast build.
- Build flags barely changed trace speed. `PreferFastIntersection` cut outdoor diffuse time by 7% and outdoor shadow by
  3%, and was 1 to 2% slower indoors. Compaction, fast build and refit support were all within 2% of default.
- Trace speed after repeated refits of deformed meshes was not measured.

## Budgets at 1280x720 [I]

Rays per pixel = budget in ms x rays/ms / 921,600. The first figure uses the median, the figure in brackets uses p95.
This is **tracing only**: no hit shading, denoising, probe work or upscaling. It assumes a busy GPU. Outdoors, 15% of
pixels are sky, so covered pixels can get about 1.17 times these values.

| Scene | Workload | 2 ms | 4 ms | 6 ms |
|---|---|---|---|---|
| cornell | primary | 3.3 (2.6) | 6.6 (5.2) | 9.9 (7.7) |
| cornell | diffuse | 2.6 (2.1) | 5.2 (4.2) | 7.7 (6.4) |
| cornell | reflect_r0.1 | 3.5 (3.5) | 7.1 (7.0) | 10.6 (10.5) |
| cornell | reflect_r0.4 | 2.9 (2.4) | 5.8 (4.7) | 8.8 (7.1) |
| cornell | shadow | 3.4 (3.3) | 6.7 (6.7) | 10.1 (10.0) |
| cornell | ao | 4.4 (3.8) | 8.8 (7.5) | 13.2 (11.3) |
| interior | primary | 2.3 (1.9) | 4.5 (3.7) | 6.8 (5.6) |
| interior | diffuse | 1.5 (1.4) | 3.1 (2.8) | 4.6 (4.3) |
| interior | reflect_r0.1 | 1.8 (1.3) | 3.7 (2.6) | 5.5 (4.0) |
| interior | reflect_r0.4 | 1.6 (1.5) | 3.1 (3.1) | 4.7 (4.6) |
| interior | shadow | 2.6 (2.5) | 5.1 (5.0) | 7.7 (7.5) |
| interior | ao | 3.0 (2.4) | 6.0 (4.8) | 9.1 (7.2) |
| outdoor | primary | 0.8 (0.8) | 1.7 (1.6) | 2.5 (2.4) |
| outdoor | diffuse | 0.6 (0.5) | 1.1 (0.9) | 1.7 (1.4) |
| outdoor | reflect_r0.1 | 0.6 (0.5) | 1.2 (1.0) | 1.8 (1.5) |
| outdoor | reflect_r0.4 | 0.5 (0.5) | 1.1 (1.1) | 1.6 (1.6) |
| outdoor | shadow | 1.2 (1.2) | 2.4 (2.4) | 3.6 (3.6) |
| outdoor | ao | 1.2 (0.9) | 2.4 (1.9) | 3.6 (2.8) |

GI samples per pixel, including hit shading and a shadow ray from the hit:

| Scene | 2 ms | 4 ms | 6 ms |
| --- | --- | --- | --- |
| cornell | 1.3 (1.1) | 2.6 (2.2) | 3.9 (3.2) |
| interior | 0.8 (0.6) | 1.6 (1.3) | 2.4 (1.9) |
| outdoor | 0.4 (0.4) | 0.8 (0.7) | 1.3 (1.1) |

What this suggests for the lighting design:

- One 8x8 octahedral probe per 16x16 pixels is 230,400 rays. At the measured screen-probe rates that is about 0.32 ms
  indoors and 0.87 ms outdoors to trace, or 0.25 rays per pixel.
- One shadow ray per pixel costs 0.78 ms indoors and 1.41 ms outdoors. One low-roughness reflection ray per pixel costs
  1.09 and 2.91 ms. Tracing reflections only where roughness is low matters most outdoors.
- Foliage is the main risk. Opaque proxies for GI rays are worth testing: forcing leaves opaque cut outdoor diffuse time
  by 34%, but it also darkens the scene, so it is a quality trade and must be reported as one.

## Reliability and caveats

- **Repeatability [M]:** an independent repeat run changed the median of all 294 trace configurations by at most 2.0%
  (typically 0.2%). Between rounds, 1 of 294 varied by more than 10%. Acceleration-structure medians repeated within 5%,
  except one 0.015 ms copy at 11%.
- **Thermal [M]:** the sentinel stayed between 1.30 and 1.38 ms over 5 minutes, and the reported thermal state stayed
  nominal. Longer runs were not tested.
- **Background load [M]:** the desktop, Parsec and Steam were running. Just before and after the runs the GPU showed mostly 0 to 30%
  use from other processes, with isolated spikes. I did not stop them. Medians look unaffected. p95 was more than 20%
  above the median in 101 of 294 configurations, probably because of that load.
- **Aborted first run:** a bug in my sentinel bookkeeping doubled a sample array on every visit. The program reached
  33 GB, pushed the Mac deep into swap and held the `heavy.sh` lock for about 9 minutes, delaying another agent's queued job,
  before I killed it. It is fixed and the program now stops above
  3 GB. No numbers from that run are used here.
- **Scenes are procedural:** rates depend on depth complexity, foliage density and camera. Two realistic views are not a
  worst case. A camera inside a dense canopy was not tested.
- **Not covered:** Metal 4 command encoding, intersection function buffers, ray tracing alongside raster work, motion,
  curves, MetalFX cost, or any other Mac.
