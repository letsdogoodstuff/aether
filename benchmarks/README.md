# Rendering benchmarks

One generator writes every scene; Cycles renders references; the comparison tool scores a test renderer against them.
Unreal has not been started and Aether has no importer yet, so only the Cycles side is verified.

## Commands

Run from the repository root. `BPY` is Blender's bundled Python (numpy 2.3.4, OpenImageIO); nothing is installed.

```sh
BPY=/Applications/Blender.app/Contents/Resources/5.2/python/bin/python3.13

python3 benchmarks/gen/generate.py                   # all scenes + analytic scenes, updates manifest.json (stdlib only)
python3 benchmarks/gen/generate.py cornell stage3    # selected scenes

$BPY benchmarks/compare/test_metrics.py              # metric tests on synthetic inputs
$BPY benchmarks/compare/analytic_check.py --render   # Cycles against closed-form answers
$BPY benchmarks/cycles/drive.py preview --spp 256    # one 640x360 image per scene camera (current ones are skipped)
$BPY benchmarks/compare/contact.py                   # contact sheets in benchmarks/images/

$BPY benchmarks/cycles/drive.py reference cornell --chunks 8
$BPY benchmarks/cycles/drive.py reference stage3 --chunks 16
$BPY benchmarks/cycles/drive.py reference stage3 --camera room_b --chunks 12

$BPY benchmarks/compare/compare.py image --scene benchmarks/out/scenes/cornell.json \
  --ref benchmarks/out/reference/cornell_main.exr --test TEST.exr --out benchmarks/out/compare/cornell
$BPY benchmarks/compare/compare.py sequence --scene benchmarks/out/scenes/stage3.json \
  --frames 'FRAMES/*.exr' [--ref REF.exr] --out benchmarks/out/compare/stage3_seq

# one image by hand (always through tools/heavy.sh)
tools/heavy.sh /Applications/Blender.app/Contents/MacOS/Blender --background --factory-startup --python-exit-code 1 \
  --python benchmarks/cycles/render.py -- --scene benchmarks/out/scenes/glossy_room.json --out x.exr \
  --spp 256 --seed 0 --frame 60
```

Each render is its own background Blender process with factory settings, holding the lock only for that image, so an
open Blender session is not touched. References are resumable: finished chunks are skipped while the scene files and
`render.py` are unchanged (both hashed). The first calibration fixes samples per chunk (about 45 s each). The first
Metal kernel compile took 108 s once.

Generated files are in `benchmarks/out/` (gitignored); `manifest.json` holds their SHA-256. Two runs of the generator
on this machine gave identical manifests.

## Scenes

| Scene | Tests | Moving or switched |
|---|---|---|
| `cornell` | colour bleeding, soft shadow | |
| `window_room` | sun and sky through one window | |
| `emissive_room` | lit only by emissive surfaces | warm panel off at frame 60 |
| `glossy_room` | mirror, roughness ramp 0.02 to 0.9 | ball crosses the view |
| `offscreen_emitter` | emitters behind the camera, off-screen reflection | |
| `furniture_room` | daylight and lamp, furniture | chair and table move |
| `stage3` | the Stage 3 gate, about 1.09 M unique triangles, cameras `main` and `room_b` | ball; lamp off at frame 60 |
| `stage3_overlap` | 100 interpenetrating slabs added (intentional) | as above |
| `stage3_sealed` | door closed, no window: camera in room B, truth is exactly 0 | |
| `furnace` | 1000 nit uniform sky | |
| `outdoor` | default look: sun, gradient sky, ground | |

`cornell` is 10x the physical 0.55 m box, on purpose (see its JSON notes).

Geometry checks run at export and fail the build: closed solids with consistent outward winding, unit normals that
agree with faces, no degenerate triangles, and no interpenetration between separate objects in any animation frame
(boxes of solid parts, so it is conservative for round shapes). Parts inside one object or group are not checked against
each other.

## Conventions (the JSON is authoritative)

- Metres, +Y up, right-handed, -Z forward. Colours are linear Rec.709. EXR values are radiance in nits, unexposed.
- **Lights.** Colours are scaled to Rec.709 luminance 1, so lumens are true. Point: intensity `lumens / 4π`, radius 0.
  Rect: one-sided Lambertian, `luminance = lumens / (π · area)`, not visible to the camera. Sun: illuminance on a
  facing surface, 0.533° disc. Cycles takes 1 lm as 1 W.
- **Emissive.** `emissive_nits` is RGB radiance; all faces of the mesh emit.
- **Sky.** `uniform` radiance, or a lat-long `.hdr`: `u = 0.5 + atan2(x, -z) / 2π`, `v = acos(y) / π`, row 0 up.
- **Materials.** `specular = 0, metallic = 0`: pure Lambert (all walls and furniture in the controlled scenes).
  `specular > 0`: Lambert plus an additive GGX lobe with F0 = 0.08 · specular, no energy compensation between them.
  `metallic = 1`: GGX with F0 = base colour. GGX alpha = roughness², single scattering (`--ggx multi` to change).
  The Lambert + GGX split follows Karis, "Real Shading in Unreal Engine 4", 2013. Cycles evaluates Fresnel from the
  IOR rather than Schlick's formula.
- **Camera.** Vertical FOV, pinhole, 16:9, box pixel filter 1 px. Exposure multiplier `1 / (1.2 · 2^EV100)`, per camera.
- **Tone map** (FLIP and PNGs only): exposure, Narkowicz ACES fit, sRGB.
- **Animation.** 60 fps, linear between keys. `lights` entries name a light or an emissive material; steps, not fades.
- **Regions.** Polygons in image coordinates [0,1], origin top left, projected from surface patches at frame 0.
- **EXR channels.** `R G B`, `depth.Z` (planar; 1e10 is a miss), `normal.XYZ` (world, +Y up), `albedo.RGB` (base colour).
  A test EXR needs `R G B`; with the other channels the report also checks geometry and material agreement.

## Path tracer settings

Metal GPU, denoising off, adaptive sampling off, path guiding off, clamping 0, filter glossy 0, light threshold 0,
32 bounces of each kind. Noise is estimated from two independent halves (odd and even seeds).

## Current references and their noise

Measured 2026-12-22, 640x360, Blender 5.2.2, from odd against even seed halves (`out/reference/*.exr.meta.json`).

| Reference | spp | relMSE | relative RMSE (worst 0.1 % dropped) | median per-pixel relative std |
|---|---|---|---|---|
| cornell main | 35,840 | 0.0000066 | 0.25 % | 0.06 % |
| stage3 main | 6,528 | 0.0037 | 6.0 % | 2.7 % |
| stage3 room_b | 5,376 | 0.0107 | 10.2 % | 6.5 % |

The Stage 3 references are noisy (small sunlit window). Region means are far steadier than pixels, but relMSE
differences near these floors mean nothing. To add samples, rerun `reference` with a larger `--chunks`.
There is no reference for the overlap variant; the sealed variant's truth is zero (its 256 spp preview is exactly zero).

## Metrics

relMSE `(t-r)² / (r² + 0.01)` on exposed values (also with the worst 0.1 % of pixels dropped), signed luminance bias,
per-region RGB and chroma ratios, LDR-FLIP (67 pixels per degree), temporal variance, frames to converge, frames to
50 % and 90 % of a step, per-frame ghosting error. `ghosting` is a function in `metrics.py`; the CLI does not call it,
because it needs a reference per frame.

`flip.py` was written from Andersson et al. 2020. On 2026-12-22 it was cross-checked against NVIDIA's
`flip-evaluator` 1.7, installed temporarily outside the repository: mean differed by at most 2e-6 and any pixel by at
most 1e-5 on a noise pair and a Cornell pair.

## Importing into Unreal (not tested; verify with the analytic scenes first)

The GLB carries geometry, normals, UVs, basic materials and cameras. Lights, sky, exposure, animation and regions exist
only in the JSON and need an import script, which has not been written.

- Units and axes change on import. Check with depth and normal buffers.
- Set material `Specular` from the JSON (0.5 is Unreal's default, so matte materials would otherwise gain a highlight).
  Whether the importer reads `KHR_materials_specular` or `KHR_materials_emissive_strength` is unknown.
- Light colour: Unreal does not normalise it, as far as we know: use `colour / max(colour)` and `lumens · max(colour)`.
  Rect light lumen-to-luminance convention, attenuation radius and barn doors must be checked with `an_rect`.
- Camera FOV is horizontal in Unreal: `2·atan(tan(vfov/2) · 16/9)`.
- The `.hdr` sky becomes a cubemap (resampled, orientation to be checked with `an_sky`). The uniform furnace sky has no
  file; make a constant cubemap.
- Exposure must be manual, and captured HDR must be converted back to unexposed nits.
- Expected to differ by design: rect lights in reflections, Fresnel formula, temporal jitter and upscaling, Nanite
  simplification (record the setting), and Lumen's handling of thin parts (4 mm curtains, 0.6 mm leaves).
