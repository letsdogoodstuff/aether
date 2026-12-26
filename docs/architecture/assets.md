# Assets

Status: for the lead, 2026-12-22. `engine/assets`, the `assets.*` commands in `engine/nexus`, and `engine/asset_gpu`.

## Flow

`read_source` (source plus every referenced file) → `cache_key` → cooked file, or `import_source` → `write_cooked`.
The importer reads only the collected bytes, so the key covers exactly what was imported. fastgltf parses JSON and
never touches the file system; accessors, sparse data and views are read with our own bounds checks.

| Header | Contents |
|---|---|
| `types.h` | `Model`: meshes, materials, textures, nodes, lights, cameras, skins, animations, warnings |
| `settings.h` | `ImportSettings` (part of the key), `ImportLimits` (bounds for hostile input) |
| `import.h`, `cooked.h` | the steps above; `check_model` |
| `mesh.h`, `texture.h`, `material.h` | processing, mips, compression, hit material |
| `database.h` | `AssetDatabase`: registry, jobs, cache, watching, search, unused, duplicates |
| `scene.h` | `instantiate` into a `World`, `asset_references` of a snapshot |

## Rules

- **Conventions.** glTF axes are ours, so no axis change. UV origin top left, CCW front. A negative node scale mirrors
  winding. `scale` applies to positions, translations, light range and clip planes.
- **Lights.** Lux passes through. Point: `lumens = 4π × candela`. Spot lumens are the flux the cone emits:
  `lumens = candela × 2π(1 - (cos inner + cos outer)/2)`, the renderer's definition inverted, so peak candela survives.
  Cones under 0.02 rad are widened (warning). Without a range: to 0.01 lx, capped 10 km.
- **Emissive.** `nits = largest factor × strength × emissive_nits_per_unit`, a setting, default 1000. Benchmark scenes
  store nits and are imported with 1.
- **Material extensions.** Imported into `MaterialData`, cooked, shown by `assets.inspect` (`material`) and reloaded:
  `KHR_materials_emissive_strength` (drawn: it is part of `emissive_nits`), and `_ior`, `_specular`, `_clearcoat`,
  `_transmission` and `_volume`, which are **not drawn yet**: neither raster nor rays read them. `KHR_materials_unlit` is
  drawn as `Material.unlit`: base colour, texture and vertex colours as they are; it gives no light, whatever its emissive says.
- **Vertex colours.** `COLOR_0` multiplies the base colour, linear, and its alpha the opacity where the alpha mode is
  `mask` or `blend`, for the camera and every ray. A material of the entity's own keeps the mesh's colours. They are held
  in 8 bits per channel if every value is a step of those, else 16; a mesh without costs no memory and
  nothing extra for the camera. The camera has pipelines of its own for coloured meshes; rays ask every hit whether there are colours.

  What that asking costs where no mesh has any (measured on an M4, 1920x1080 native, headless, 1024 frames a run,
  medians of three runs, main 853881d without and with vertex colours; GPU ms of the whole picture, of `gi.trace`):

  | view | radiance | radiance `gi.trace` | fast |
  |---|---|---|---|
  | village at eye level | 19.55 to 19.63 (+0.08) | 2.16 to 2.24 (+0.08) | 9.16 to 9.08 (noise) |
  | vault at eye level | 19.33 to 19.39 (+0.06) | 1.40 to 1.47 (+0.06) | 10.41 to 10.40 (noise) |

  Handing the colour of a hit on as one packed 32-bit number instead of floats was no faster and lost precision.
- **Said, not dropped.** What an import reads and the renderer does not draw is a warning of the model (`not_drawn`).
- **Per-texture sampling.** `MaterialData` keeps each reference's UV set and transform, and each texture its wrap modes.
  The camera draws each texture with its own transform and wrap modes for U and V. Rays (shadows of masked surfaces, GI,
  reflections) place and wrap all textures of a material like its first one, and only UV set 0 exists. The scene reports an
  issue where a second UV set is wanted or the transforms of one material differ, but not where only its wrap modes do.
- **Materials.** Submeshes carry default materials; `MeshRenderer.material` overrides all of them.
- **References.** `dir/file.glb`, `dir/file.glb#mesh/<name>`, `#material/`, `#texture/`; the index replaces a name that
  is empty, numeric or repeated, so renaming or reordering such items changes their references.
- **Geometry.** Per primitive: flat normals if missing, MikkTSpace tangents if missing (none for a mesh without UVs), weld, cache and overdraw order.
  Each LOD is simplified from full detail with its error in metres, into the same vertices; none needs another, so the
  levels of a part with 20,000 triangles or more are made two at a time (the importing thread and one of the importer's
  workers, at a lower priority), with the same result byte for byte. Not while a game is playing: then one at a time, as
  an even picture matters more than a second (two at once gave a longer picture in 2 of 18 runs with the model placed
  live, against none without). A 2-million-triangle model on an M4: 6.5 s to 3.45 s when nothing plays, 4.4 s while
  playing (which is what no longer cooking meshlets gave by itself). Lower priority: macOS; Windows written, not run;
  Linux unchanged.
  Borders are locked when a mesh has several materials. No meshlets and no ray proxy are cooked: nothing drew with them.
  Settings files that still name `meshlet_*` or `ray_proxy_*` are read as before, with one note in the log. The field
  `ray_triangles` is gone from the answers that describe an asset; rays trace the `triangles`.
- **Hit material** (`radiance.md`). Factors plus at most three textures (base colour and opacity, metallic-roughness,
  emissive), and `MaterialData::hit` constants: texture means times factors with RMS error, and for masks the passing
  fraction. Vertex colour is not in the constants. Means cover the whole texture, not only the area the UVs use.
- **Mips.** RGBA8. Colour averaged in linear light (alpha-weighted if masked or blended), normals renormalised, mask
  coverage preserved by rescaling alpha.
- **Compression.** Cook step: BC7 for colour and data, BC5 for normals (Z rebuilt when sampled).
  `ImportSettings::compression` is `fast` (default, editing), `slow` (packaging) or `none`. A new import is published
  as RGBA8 (or as a preview, see Memory); one background encode at a time then publishes BC under the same handles with a higher version. Only the
  final form is cached. A top size not divisible by 4 stays RGBA8 (warning). Needs BC formats in the RHI; until the
  device reports BC support the host sets `none` and uploads RGBA8.
- **Cooked file.** Magic, version, size, XXH64, then key and Model, little-endian. Counts are checked before allocating
  and every index after reading. Cache files are named by SHA-256 of importer version, format version, settings,
  source and dependencies.
- **Threads.** One owner thread calls the database. Imports and encodes are jobs; nothing changes until
  `apply_completed()`, called with `poll_files()` at the tick boundary. Handles are stable, `model()` returns an immutable shared object, a newer request supersedes an older
  one, and a failed import keeps the last good content (status `stale`, with errors).
- **Watching.** `poll_files()` compares size and modification time; a change must be seen unchanged twice.
  `forget_deleted()` drops sources whose files are gone, with their handles.
- **Textures by content.** `TextureData::key` names what a texture was made from: the image's bytes and the settings
  that change the result. One key is decoded, encoded, cached and held once, whichever models use it; who asks while
  another job is making it waits for that one. A cooked file (version 5) holds no bytes for a texture that has its own
  file, `<key>.aetex` beside it. Bytes are held by the models that use them and go with the last one. A changed image
  has another key, so every model that names it gets the new one when it is imported again.
- **Cache.** Least recently used cooked and texture files are removed above `max_cache_bytes` (default 4 GiB;
  `trim_cache()`). A texture file that is gone makes the model import again.
- **Untrusted input.** Paths are confined to the asset root after resolving symlinks. Unsupported required extensions
  fail; ignored ones are warnings.
- **STL** (binary or ASCII) is turned into a GLB with one mesh, `model`, Z-up to Y-up, and imported as one.
- **Players' files** (`DatabaseConfig::files`, [nexus.md](nexus.md)) are sources named `user:<file>` beside the
  project's: imported from their own folder with their own cache and limits, in a shipped game too. They are not
  watched, scanned or given `.import` settings, and one that refers to another file fails.

## Memory
macOS keeps large blocks freed to malloc and charges them to the process, so buffers of 1 MiB and more are mapped
and unmapped on their own (`aether/platform/pages.h`: `LargeVector`, `LargeString`, malloc-style functions). Used
for file contents, pixels, mips, geometry, cooked files, and through their hooks stb, meshoptimizer and MikkTSpace;
fastgltf reads from and decodes into such buffers. Its own tables, bc7enc and yyjson stay on the heap. Sanitizer
builds use malloc throughout. Peak is bounded by `ImportLimits::max_decoding_bytes` (256 MiB of images being worked
on) and `DatabaseConfig::max_uncompressed_bytes` (192 MiB of RGBA8 waiting for the encoder). A model alone is always
published at full size. One that does not fit while others are held is published as a **preview**: each image is
halved to at most 512 px as soon as it is decoded, the model carries the warning `texture_preview` and `encoding`
stays true. Reduced pictures are shared by content like full ones, so a large load holds one of each image, not one
per waiting model. The encoder starts when no import is running; it first compresses what is held as RGBA8, then imports the
previewed sources again, smallest first, one at a time, and publishes the full textures. Pictures say so: `capture` and
`capture.video` wait for what the scene uses to be final (`wait_for_assets`, default true; false for
`window.record` and for a video of the running world), at most 30 s (`wait_limit_s`), without holding up other
commands; a picture or video taken before that carries the warning `textures_incomplete` with the paths.
`assets.search`, `status` and `window.status` count the `previews`.

Measured (release, M4, three runs; DamagedHelmet twice, Lantern, FlightHelmet, LightsPunctualLamp imported
together through MCP, `/usr/bin/footprint`; other agents were building and testing on the machine):

| | first import | all five again, cache deleted |
|---|---|---|
| peak footprint | 580-595 MB | 618-644 MB |
| footprint afterwards | 220-225 MB | 228-230 MB |
| until every model is visible | 0.53-0.74 s | 0.53-0.73 s |
| until every texture is full and compressed | 4.4-6.4 s | unchanged content is kept |

The price is the last row: the previewed images are decoded twice and compressed one model at a time (2.5 s before,
when models that did not fit were compressed during the import and appeared only then).

**Texel bytes after the upload** (`aether/assets/pixels.h`, `DatabaseConfig::release_pixels`, on in the engine). A
final model whose cooked file is in the cache is published without its texel bytes; sizes, names, materials and all
geometry stay. The first uploads take them from memory, and they are freed when the last renderer that holds them has
copied them. A renderer that comes later (the capture renderer, a new device) reads them again: one thread for the
process, one file at a time, at most 1 GB of cooked files a second (validation.md: memory traffic), at most two models
per renderer waiting or uploading, and one read however many ask. The thread that records frames does not wait; a
capture does. A cooked file that is gone or damaged is made again from the source (a capture that meets a damaged one
says `textures_incomplete`); without the source too, a renderer that does not have the textures shows flat colours and
the asset is `asset_missing`. Models that no renderer has drawn keep their bytes. Models that are not final, or have no
cooked file (cache off, too large, not written), keep them as before.

Measured (release, M4, the village with three models in a 1920x1080 window, `footprint`, 10 s after loading; other
agents working on the machine): 705 to 594 MB in fast, 923 to 789 MB in radiance. The first capture, which reads the
three models again, took 150 ms instead of 80 ms in fast and 339 ms instead of 275 ms in radiance; the second is
unchanged. 100 models asked for at once: 4.3 GB of cooked files in 5.0 s.

## Commands
`assets.import`, `scan`, `search`, `inspect`, `dependencies`, `unused`, `duplicates`, `instantiate`
(`commands_assets.cpp`; `aether describe` is the reference). Import and scan return at once; progress and errors show
in `assets.inspect` and `status`. Results are swapped in at the tick boundary and files are polled there twice a
second. The asset root is the project directory, the cache `.aether/asset_cache`; import needs `asset.write`
(optionally `asset.write:dir/**`). `instantiate` is one undoable commit. Asset IDs last as long as the engine,
references are stable.

Nobody has to import what a scene names: a loaded or recovered scene, and any command, undo or transaction that sets
a reference, imports the referenced files (only those, only inside the project, from the cooked cache where it fits)
in the background, while the window draws what it has. A reference that shows nothing, or not yet, is a warning
`asset_missing` or `asset_loading` with entity and reference in captures and videos, and listed by `window.status` and
`scene.validate`. A session that may edit the scene may
cause an import by setting a reference; an import reads a file of the project and writes only the cache. Only what a
command changed is looked at; the whole scene only after it was replaced by a load or a recovery.

Import settings that differ from the default are kept in `<file>.import` beside the source, a small JSON file meant to
be committed with the project (`{"version": 1, "scale": 2}`). `assets.import` with settings writes it (a setting not
given keeps its value) and removes it when everything is back to default; it is the one thing an import command writes
outside the cache. A change of the file on disk is a changed source. Unknown fields and a newer version are kept, what
is understood is used, and the asset says so (warning `import_settings`, also in `scene.validate` and captures). A file
that cannot be read at all gives the defaults and that warning, and is never overwritten.

## GPU upload (`engine/asset_gpu`)

The database's thread calls `resolve(database, handles)`; `AssetGpu::update(commands, wanted)` takes those
snapshots on the thread that records the frame and never touches the database. `texture(handle)` finds a texture
asset that something names directly. All RtScene ids from here have bit 48 (`kRtIdBase`) set. Per mesh: positions, attributes (normal, uv0,
tangent; 36 bytes), u32 indices with all LODs. Per model: a 160-byte `GpuMaterial` buffer with texture and
sampler descriptors. A placeholder cube shows until a model is complete; a reload uploads beside the old version,
keeps unchanged meshes and textures, then swaps, and the device defers the release. Defaults: 1 GiB budget, 32 MiB a
frame (a larger mip goes alone). Over budget, unwanted models are evicted; if still too big the model is refused and
counted, never downscaled. Without BC support textures are decoded to RGBA8 on the calling thread (not on Metal).
Measured (`assets_gpu_bench`, release, M4; BC on, MB of buffers and texels RGBA8 -> BC, upload including a GPU wait
per frame, all read back identical): DamagedHelmet 113 -> 29, 4 ms; FlightHelmet 291 -> 77, 13 ms; Lantern 90 -> 23,
4 ms; `furniture_room` (untextured) 14, 4 ms.
`append_rt` gives `RtScene` compact CPU copies of the full detail and shares the textures, but **the renderer does not
use it for meshes**: it builds its own ray scene from the levels its pictures show (`radiance.md`, Detail levels). Rays see base colour, opacity, metallic-roughness and emissive, not normal or
occlusion maps (`RtMaterial` has none).
`AssetMeshSource` (target `aether_asset_mesh_source`) is the renderer's `MeshSource`; the renderer does not call
`asset_gpu` or it yet.

## Not imported

Morph targets, `TEXCOORD_2+`, `COLOR_1+`, `JOINTS_1`, points and lines, GPU instancing, Draco, meshopt compression, KTX2 and WebP,
sheen, iridescence, anisotropy and other material extensions (warnings; specular-glossiness is approximated).
16-bit images become 8-bit. Skins and animations are played by `animation`; cubic curves are resampled at 60 Hz there.

## Measured import and cook times

`build/assets-release/tests/assets_bench`, release, Apple M4, 9 workers, other builds running (load about 3 before
the run), so treat as rough. Import is to RGBA8 (median of 3); "cached" loads an RGBA8 cooked file. BC columns are
one run of the encode alone. Times in ms, cooked sizes in MB.

| Model | triangles | 1 thread | jobs | cached | BC fast | BC slow | cooked RGBA8 | cooked BC |
|---|---|---|---|---|---|---|---|---|
| BoxTextured | 12 | 4.9 | 3.3 | 0.1 | 6 | 1 | 0.35 | 0.09 |
| Fox | 576 | 32 | 31 | 1.4 | 6 | 8 | 5.8 | 1.6 |
| DamagedHelmet | 15,452 | 538 | 203 | 28 | 232 | 732 | 113 | 29 |
| Lantern | 5,394 | 479 | 161 | 40 | 123 | 292 | 90 | 23 |
| LightsPunctualLamp | 6,000 | 433 | 160 | 26 | 113 | 264 | 93 | 24 |
| FlightHelmet | 94,722 | 1795 | 386 | 187 | 694 | 1927 | 292 | 78 |

Encoder quality, single thread, PSNR in dB on 2048² textures of DamagedHelmet / FlightHelmet: BC7 fast colour
47.9/52.4, BC7 slow 48.4/52.8, BC5 normals (RG) 53.1/44.0. Encoder: `bc7enc_rdo`. DX12 support for BC5 and BC7 is
sourced, unvalidated here: https://learn.microsoft.com/en-us/windows/win32/direct3d11/texture-block-compression-in-direct3d-11.

## Dependencies and licences

See `docs/dependencies.md`; MikkTSpace is built from a copy altered to fix undefined behaviour.

## Test models
Khronos glTF-Sample-Assets at `6927e3f7`, fetched by `tests/assets/fetch_samples.sh` into `.cache`, never committed.
Licences from each model's `LICENSE.md`: CC-BY-4.0 for BoxTextured (plus Cesium logo terms), NormalTangentMirrorTest,
AlphaBlendModeTest, EmissiveStrengthTest, TextureSettingsTest, LightsPunctualLamp; CC0-1.0 for FlightHelmet and
Lantern; CC0-1.0 and CC-BY-4.0 for Fox; **CC-BY-NC-4.0 and CC-BY-4.0 for DamagedHelmet** (testing only, never ship).

## Limits
- CPU hit sampling of BC textures decodes a block per texel. Cached files are checksummed, not authenticated.
- Fuzzing is a seeded mutation loop (Apple clang has no libFuzzer), so not coverage-guided. No leak checking.
- One model larger than the memory limits still needs what it needs.
- Only the unique triangles of a model are budgeted (1.5 M, a warning; rays trace every one), not instances or overlap.
