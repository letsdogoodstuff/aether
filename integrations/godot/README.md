# Aether lighting for Godot

The add-on pairs a Godot camera with Aether's Metal renderer. Godot draws the scene with the game's materials. Aether traces the real geometry, lights that image and presents it one frame later. Godot still draws overlays, transparent effects, labels and the UI. Use an Apple silicon Mac with Metal, Godot 4.8 and Forward+. The extension runs in the stock application.

## Install a built kit

The arm64 library built with the settings below requires macOS 26 or later. The application and the add-on must both run natively.

Copy the complete `addons/aether` folder to the root of the project. It contains the extension descriptor, `aether_view.gd`, the matching `bin/aether_godot.dylib`, and the compiled `shaders/*.shader` files. Keep the empty `shaders/.gdignore`. Do not mix native and script versions. Quit a running editor before replacing a library it has loaded.

Open the project once before running it. For a fresh headless install, let the editor finish discovering extensions before the import exits. On Godot 4.8, an immediate first `--import` in a nearly empty project can crash during shutdown, including with the original library.

```sh
GODOT=/Applications/Godot.app/Contents/MacOS/Godot
"$GODOT" --headless --path /path/to/game --editor --quit-after 45
"$GODOT" --headless --path /path/to/game --import
```

The shader packages must be available as real files. These instructions cover an imported project on disk. A packed game needs the packages deployed separately and `view.shaders` set to their absolute directory. If the native kit is optional, install the descriptor with its dylib so Godot does not attempt to load a missing library.

### Check and update a project

Build and package from the same Aether checkout. For a trusted ZIP from this version's `pack.py`, compare a project against it with:

```sh
python3 integrations/godot/install.py build/Aether-Godot.zip /path/to/game
```

The command checks the archive and compares every file, including the native extension and the shader set. It reports old shader packages and exits with an error on a mismatch. To install, close the running game and editor, append `--install` and rerun. It verifies a fresh folder, keeps existing resource IDs and moves any prior installation under the project's `.godot/aether-backup-*` directory. Save custom files elsewhere first. Godot can regenerate or clear that cache. Reimport after replacement. `addons/aether/AETHER_VERSION.txt` records the source commit. A checksum detects damage and partial updates. Only use kits from a source you trust.

When running the installer from an Aether Git checkout, add `--source` to verify that the recorded commit is on the current branch, the tracked rendering and binding inputs match that commit, and the package includes the checkout's exact add-on scripts and descriptor. This works without a build directory. It tolerates later changes to tests or other integrations. Keep using a trusted archive built from a clean checkout. Kits built with the current packer include fingerprints of the native inputs, library and shaders. See [Verifying a Godot build](PACKAGING.md) for rebuilding, checking an older archive and the limits of these checks.

For optional main-thread timings, enable `view.measure_host`, then call `view.host_times()` after `RenderingServer.frame_post_draw`. Values in ms cover edits, submission (including back-pressure), scene following, paint setup, joints and scene data. By default `edits` includes `batches` (GridMap, CSG and MultiMesh) and `projections` (Decal). Call `view.host_times(true)` to get separate stage times you can sum. These are separate from `gpu_times()`. Neither diagnostic is an end-to-end frame rate.

## Use in a game

```gdscript
const AetherView = preload("res://addons/aether/aether_view.gd")
var view := AetherView.new()

func _ready():
    if not AetherView.available():
        return
    add_child(view)
    view.environment = $WorldEnvironment.environment
    view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
    view.set_quality(true, 2.0 / 3.0)
    if not view.begin($Camera3D):
        push_warning(view.problem)
```

Use one view in the camera's viewport. Choose `set_quality(false, 2.0/3.0)` for direct and sky light, `set_quality(true, 2.0/3.0)` for bounced light and reflections with reconstruction or `set_quality(true, 1.0)` for native resolution. Call it while active to switch. The next draw reallocates the shared images, retaining scene geometry.

In direct mode the Godot draw supplies the visible color and emission. Aether submits just the image models required for cutout shadows, opacity and light patterns. CPU copies remain registered for the switch back to radiance. `view.image_status()` reports `registered_pictures` and `ray_pictures` for diagnosing the difference. These count image handles. Texture sharing, native allocations and pending uploads affect actual memory.

- Use `jump()` on a cut and `restart()` when replacing the level. Bind the new camera and environment if they changed. Both leave the last picture on screen until the next one is available.
- Call `discard_picture()` when the outgoing image must disappear immediately, for example when closing a character preview. It drops pending input, clears lighting history and returns to the game camera until a fresh picture is ready. Change any outgoing models in the same update. `has_picture()` is false during this gap, startup and resize, and after `end()`.
- On startup with a Godot sky, Aether lets the sky render for up to three frames before lighting the first picture. This keeps an empty sky out of the lighting history. For an optional transition with a safe previous picture, call `view.hold_window()` in `RenderingServer.frame_pre_draw` while `view.on` and `not view.has_picture()`. This holds the whole destination window, including its UI, for that draw while the offscreen cameras keep updating. The window resumes after the draw or immediately on `discard_picture()` or `end()`. The default budget is four consecutive holds. Handle a false return by drawing a fallback. SubViewport hosts and hard cuts never hold. A window already disabled by the host stays disabled.
- Call `view.prepare_geometry()` after attaching a large batch during an explicit loading screen. This optional main-thread call drains pending node and mesh work before control returns to the player. It can block. A true result means the queues are empty. A false result means the view is inactive, the camera is absent or a callback queued more work. The next draw still supplies final skin poses and submits the structures to Metal. Call `restart()` separately for a level change. Ordinary live additions keep their incremental processing budget.
- For an enclosed moving room, call `view.set_motion_frame(anchor)` with its `Node3D` while the camera rides inside. Aether subtracts the anchor's translation from geometry, local lights and its own eye. The light cache then stays with the interior. Godot cameras, layers, overlays, distance fades and collision coordinates remain in world space. Rotation still uses world axes. Release with `view.set_motion_frame(null)`. Both transitions restart history. Removing the anchor also releases it. Changing the origin resubmits instance positions, so cull the hidden exterior while travelling. If the anchor stays still whenever the doors are open, select it at the preceding scene cut and leave it selected through both landings. Loading scenery behind shut doors can then keep the cabin history. Use `restart()` for a genuine change of level. Leave the frame unset when the vehicle can move independently of the viewer.
- Set `animated_materials` while a shader animates otherwise stationary surfaces, such as water ripples. A still camera and scene can otherwise accumulate fine detail across frames. `image_status()` reports the consecutive still frames and the configured upscaler.
- The two paint cameras follow the host's texture bias, compensate for their internal width and apply `temporal_mipmap_bias`. The default −0.5 matches [Godot's automatic temporal antialiasing offset](https://docs.godotengine.org/en/latest/classes/class_viewport.html#class-viewport-property-texture-mipmap-bias). Try 0 for textures prone to shimmer, or when your shader already compensates. The setting changes the sampled mips before lighting and leaves the host viewport alone.
- Save and suspend the game's SDFGI, SSAO, SSIL and SSR while Aether renders. Use viewport scale 1 to avoid a second reconstruction. Keep the game's own settings for restoration. The view saves its camera attachment, visual layers and viewport antialiasing. Call `end()` before freeing it or going back to Godot lighting.
- Use `view.on`, `view.problem` and `view.drawn` to show current status. `gpu_times()` returns and clears up to 4,096 recent Aether submission times. Use whole-frame timings when comparing with another renderer.
- Reserve layers 20 for painted surfaces, 19 for lights, 18 for native overlays and decal visibility and 17 for emissive geometry. Keep gameplay on other layers.

## Stylized lighting

The optional style shapes direct and returning light separately in the renderer, before glow, tone mapping and the host UI. It uses the same world, skinning, shadows, motion and camera as Realistic. No additional fullscreen pass or game assets are required. Realistic is the default. A game can keep quality and style as two separate settings.

```gdscript
view.set_quality(true, 2.0 / 3.0)
var ok := view.set_style("Stylized", {
    "bands": 3, "shadow_color": Color(0.76, 0.84, 1.08),
    "shadow_strength": 0.56, "bounce_saturation": 1.12, "spill": 1.18
})
# Change just one override, retaining the others.
var ink := view.style_parameters()
ink.haze = 0.23
view.set_style("Stylized", ink)
view.set_style("Realistic")
```

Each call replaces all overrides. Unknown settings, invalid values or an unsupported native kit return false, retaining the previous style. `View.style_defaults(full_resolution)` and `View.valid_style(name, overrides)` work before a view is running. Read back `view.get_style()` and `view.style_parameters()` for the requested style and resolved parameters. Overrides survive resizing and `restart()`. Store overrides in the host's preferences. Omit `reflection_detail` to keep automatic selection after quality changes.

| Setting | Values | Effect |
| --- | --- | --- |
| `shadow_color`, `shadow_strength` | linear Color channels 0–2, strength 0–1 | Tint for shaded surfaces and the weight of soft-edged bands |
| `bands` | integer 2–8 | Levels in diffuse response, with feathered transitions |
| `bounce_saturation`, `bounce_strength` | 0–2 each | Chroma and amount of indirect light, including sky ambient on Fast |
| `highlight_softness` | 0–1 | Roll off strong direct highlights |
| `haze_color`, `haze` | linear Color channels 0–2, strength 0–1 | Distance tint applied only to solid geometry |
| `reflection_detail` | 0–1 | Radiance only. 0 uses local irradiance for broad highlights, with no dedicated reflection rays. Positive values trace polished surfaces and move progressively rougher surfaces from probes to rays. 1 uses the full roughness range of Realistic. |
| `spill` | 0–3 | Secondary-ray emission multiplier, on top of the host's emission_spill. Does not change the primary lamp or surfaces excluded from lighting. |

With radiance on, the style budgets less work for cached lighting and higher bounces. Reduced internal scales default to local highlights, native resolution to 0.46 detail. Set 1 explicitly in a scene that relies on glossy reflections. Fast retains direct light, shadow rays and ambient light only. A change of lighting path can rebuild caches. Change it at a cut if the first few settling frames matter.

### Optional character material

`aether_figure.gdshader` is a standalone spatial material with an optional texture (`pattern`), `pigment`, `vertex_mode` (0 unused, 1 linear, 2 sRGB), and `surface` (roughness, metallic). Assign a region per material, 0 fabric, 1 skin, 2 eyes, 3 hair, 4 leather, 5 metal. Pass the world-space direction toward the key light in `toward_sun`. Controls include `amount`, `daylight`, `rim` and `face_fill`. Its `cutoff` defaults to zero for opaque surfaces. For lashes, hair and cloth cutouts, set it to the texture alpha threshold, for example `0.5`. The visible surface and the rays both use the mask. Call `view.refresh(instance)` after changing the mask. It needs no custom light function. The small graphic lift for eyes and contours uses the emission pass. Aether recognises this kit material, mirrors its base colour, vertex mode, texture and finish for rays and sets `glow_lights=false` so the lift stays local. A custom `look` can override individual fields. Games with their own figure materials can leave it unused.

Run `AETHER_GODOT_TESTS=stylized integrations/godot/tests/run.sh` for a standalone round trip through the three quality settings, reflection changes, emissive feedback and world resets. The normal suite includes this test.

## Scene support

- **Skeletons.** The view reads the [registered skin](https://docs.godotengine.org/en/latest/classes/class_meshinstance3d.html#class-meshinstance3d-method-get-skin-reference) from the rendering server just before drawing. Independent poses share a mesh. Metal skins the ray geometry and updates bounds so shadows and reflected silhouettes follow the bones. Four weights per vertex are native. For eight weights, repeated bones are merged and the strongest four are normalized. Morph targets and shader-only vertex motion do not deform ray geometry.
  The current godot-cpp profile includes `RenderingServer`. With that binding the extension reads the final palette directly and shares reads of the same registered skin within one pre-draw callback. Kits without the optional `pose_skeleton` entry point use the original packed path. Set `view.native_palettes = false` to force the reference path for comparison. With `view.measure_host = true`, compare `view.host_times().joints` after drawing the same animated frames.
- **Rigid meshes.** Compatible surfaces on a single rigid object share a ray acceleration structure. Materials still have individual slots. Different shadow flags, cutouts and animated skins stay separate. Joined copies use additional CPU memory while those meshes are resident. Repeated sets of surfaces reuse their copy.
- **Live mesh edits.** Edit active resources on the scene thread. When a mesh emits `changed`, the view queues all its owners together, including instances that share a static group. Repeated edits within a batch use a single new geometry revision. If your mesh update method is silent, call `mesh.emit_changed()` once after editing. The regular scene check samples replacements and `cast_shadow` changes once per 16 frames. For a time-sensitive change call `view.refresh(node)` and then `view.prepare_geometry()` before the next draw. This can block. The `casts` value supplied by a custom look callback takes precedence over the node setting.
- **Moving geometry.** With the `GeometryInstance3D` binding, a main-thread filter compares each active node with its last committed world transform and visibility. The script handles changes, distance limits and the same staggered material checks. The filter stores no engine references. Set `view.native_follow = false` for the original script walk. Older libraries without `follow_candidates` and double-precision builds use that path automatically. Compare `view.host_times().follow` on matching frames with `view.measure_host = true`.
- **Shared static structures.** Give several rigid MeshInstance3D nodes the same metadata with `node.set_meta(&"aether_static_group", &"station_roof")` before attaching the view. This helps when several large, overlapping meshes have identical global transforms, e.g. nearby walls, beams and wiring authored in world coordinates. Aether groups their triangles for ray queries. Godot keeps all original drawables. Each material and shadow flag is preserved. A hidden member, a change in visibility range or a mesh replacement rebuilds the affected group. A moving member detaches until refreshed. Choose small groups of permanent neighbors and avoid fast-changing visibility or animated nodes. Different transforms, skinning and MultiMesh instances remain separate. This is opt-in. After changing metadata call `view.refresh(node)`.
- **Diagonal structures.** For rigid groups with at least 64 triangles the adapter evaluates a horizontal rotation suggested by the long edges. It changes the local coordinates of the ray mesh when the summed surface area of triangle bounding boxes falls by more than 15%. The inverse change travels with every instance. This can reduce search work for overlapping beams and walls. The original vertices stay in Godot, so rasterization, walkable collision, visibility bounds and editing are unaffected. `view.image_status().aligned_parts` counts material parts of aligned groups, including hidden instances. The `axes` test compares projected shadows and gaps for two instances of a diagonal lattice, then moves, scales, replaces and removes them.
- **Visibility ranges.** Rays follow the [instance range](https://docs.godotengine.org/en/4.8/classes/class_geometryinstance3d.html#class-geometryinstance3d-property-visibility-range-begin) around the transformed bounding-box center, including custom bounds and the two margins. An offscreen caster in range can still shadow the frame. Hard cutoffs keep their previous state across the margin. A fading object stays solid to rays up to its outer threshold. This is a distance test per instance, independent of the renderer’s visibility-parent graph and occlusion tests. Buffers stay resident for a fast return. Refresh after changing fade mode or the bounds of an instance using a separate emission mesh. The isolated `ranges.gd` test photographs an offset mesh and checks its shadow in both directions, including live range and bounds edits.
- **MultiMesh.** Three-dimensional instance transforms, visible counts and instance color multipliers work with shared mesh data. The buffer stride includes custom data. Aether does not interpret arbitrary shader logic in that data. Changes to CPU-visible buffers are polled. Account for buffer reads in very large or GPU-generated forests. Godot keeps no copy of a buffer that a game sets whole (`multimesh.buffer = …`), so each poll waits for the graphics card: 14 ms per picture for a meadow on an M4. Give such a node `node.set_meta("aether_still", true)`. Aether then reads it once, and again after `view.refresh(node)`. Grass too fine for rays can stay out of them with shadow casting off and `node.set_meta("aether_rays", false)`.
- **GridMap and CSG.** [Grid cells](https://docs.godotengine.org/en/latest/classes/class_gridmap.html#class-gridmap-method-get-meshes) are grouped by mesh in temporary internal batches. The source map and collisions stay in place. Cells are checked every eight frames. Call `refresh(grid)` after an edit for the next update. [CSG](https://docs.godotengine.org/en/latest/classes/class_csgshape3d.html) contributes the evaluated root mesh after Godot finishes its Boolean operations. Operands do not become separate solid objects.
- **Custom lighting.** A shader with a visible `void light()` declaration runs in Godot's regular light pass. Its geometry participates in Aether rays and depth testing. The entire node takes this path, including other surfaces on the same node. Ray hits use the material approximation. They cannot execute a Godot shader function. Use `set_meta("aether", "native")` for functions hidden in includes or macros.
- **Camera projection.** Traced indirect light and reflections need a perspective camera. An orthographic view uses direct lighting at the requested scale. On return to perspective the original quality resumes. Inspect `view.using_radiance` after a frame for the actual mode. `view.radiance` records the requested mode.
- **Direct-only interiors.** For an unshadowed `OmniLight3D` inside a room, `lamp.set_meta(&"aether_fast_fill", 0.5)` opts into a soft, diffuse approximation of reflected light when `view.radiance` is false. A value from 0 to 1 scales the lamp’s indirect energy. A value of zero or no metadata leaves the ordinary light unchanged. The fill uses the current lamp color, range, size, energy and distance falloff. It fades at the lamp’s boundary and adds no specular highlight. It has no knowledge of walls inside that range. Choose short, interior lights and check both sides of adjoining walls. Shadow casters, spotlights, the sun and modes with traced indirect light ignore the setting.
- **Local lamps for emissive surfaces.** If a paper shade, shop sign or other glowing mesh supplies its own bounced light, a point or spot lamp can stand in for it when radiance is off. Set `lamp.set_meta(&"aether_direct_only", true)` on the lamp. Aether skips that lamp while tracing radiance and restores it on the direct path, including the orthographic fallback. Ordinary visibility, energy and range still apply. To omit it from Godot’s native lighting too, set `lamp.layers = 0` and `lamp.light_bake_mode = Light3D.BAKE_DISABLED` before the lamp enters the tree. The add-on restores the original layer mask on shutdown. Use `aether_fast_fill` above only if the stand-in is an unshadowed point lamp and needs more diffuse spread.
- **Lights.** The bridge follows light energy, shadow enablement, shadow opacity, light and shadow distance fades, direct specular strength, indirect energy, the Omni/Spot distance exponent and the Spot edge. Analytic highlights on a surface seen in a reflection also follow `light_specular`. Setting it to zero leaves diffuse light, indirect light and reflections of luminous geometry intact. For bounced lighting the irradiance cache tests the range of every submitted lamp at each cell. A newly visible group no longer displaces lights beyond slot 64. The renderer still takes up to 256 lights for a view. The optional `aether_no_shadow` metadata on a lamp disables its ray shadows. Set `view.physical_lamps = true` to let light fade with the square of the distance as in nature and in Unreal, whatever Godot's attenuation says: a lamp is then as bright as in Godot halfway to the end of its range, and brighter closer to it. Set `view.full_shadows = true` in a game that weakens or switches off shadows only to save Godot's shadow maps: every lamp then casts a whole shadow, except those with that metadata. When an unshadowed bulb is enclosed in a fixture its light can still reach the room. Keep the library, script and shader packages together. A zero light size or angular distance gives a hard edge. Nonzero sizes sample a finite source. No minimum radius is imposed.
- **Atmosphere.** The environment's [sky contribution](https://docs.godotengine.org/en/latest/classes/class_environment.html#class-environment-property-ambient-light-sky-contribution) and explicit ambient color are kept separate. Godot applies its fog and final display transform.
- **Projection updates.** The bindings for Decal and Texture2D enable a main-thread check of each projector's current pose and appearance. Only changed items need individual script processing. Added or removed nodes, camera and receiver masks, visibility or emission participation always trigger the full routing pass. Set `view.native_decals = false` to run the reference scan. Older bindings use it automatically.
- **Projected marks.** The [Godot Decal](https://docs.godotengine.org/en/stable/classes/class_decal.html) projector must be visible to the paint camera. Its receiver mask is independent of its own visibility layer. Aether changes visibility on the rendering server and temporarily reserves bits in the projector’s cull mask. Stopping the view or detaching the projector restores that mask. A visible mark in motion ends still accumulation even when the receiver is stationary. Marks that are hidden, excluded by the camera or have no receiver layers can keep moving without disrupting a held view. Albedo, normal and material projections take part in the primary raster pass. Emission also requires the receiving surface in the emission pass. Limit luminous projections to the layers that need them to keep the pass small. Secondary ray hits use the underlying surface, without sampling the projector atlas. Keep layers 17–20 reserved. Test selective masks alongside any custom rendering-server overlays.
- **Soft sun.** On a painted view with a ray-traced sun, the renderer reconstructs visibility over neighboring pixels on the same receiving plane. Their normal, depth and orientation to the sun have to agree. The reconstruction leaves surface color, emission, lamps and reflected light separate. The sun is sorted before local lights. The first sun supplies the visibility channel. The filter compares a tight and a wide neighborhood, favoring the tight estimate at a coherent contact edge. It runs on soft sources only. The small range lights of a street also benefit from conservative receiver bounds per 8 × 8 tile in the direct ray pass.
- **Emissive materials.** A separate black-environment pass draws just the emitters with their original shaders. Its depth is matched to the visible surface. Emission enters the lighting pipeline before temporal reconstruction, including values below white. Supply `emits(material)` to classify a shared shader by material if few of its instances emit.

### Mixed buildings and signs

For a rigid `MeshInstance3D` with an `ArrayMesh` and only a few luminous surfaces, try `node.set_meta("aether_static_emission", true)` before starting the view. An example is a batched shop wall with windows and lit lettering. The emission pass then draws a [subset of the surfaces](https://docs.godotengine.org/en/latest/classes/class_renderingserver.html#class-renderingserver-method-mesh-create-from-surfaces). Ordinary drawing and rays still use the intact mesh. Non-emissive occluders are accounted for by the depth of the ordinary pass. This is off by default.

The subset costs an initial surface read and an additional GPU copy of just those surfaces per eligible instance. Use this on large, distinct static batches. Measure the cost before applying it to a forest of repeated instances. Visibility, transforms and shared material uniforms follow the original. Call `refresh(node)` after editing the geometry, emission classification, draw distance or overrides. Leave it off for per-instance uniforms, procedural deformations, runtime vertex edits and special visibility rules. Skins, blend shapes, visibility parents and material overlays stay on the regular path. `parts.gd` compares both paths, moves the object and checks cleanup on replacement and stop.

## Materials and markers

Set the node's `aether` metadata to `paint`, `behind`, `over`, `native` or `off` to override the default. A transparent marker usually belongs to `over`. Use `view.overlays` for a next-pass marker and `refresh(node)` after changing materials or metadata. Keeping custom shaders on the native path can incur Godot light and shadow costs.

Aether samples a slightly different point inside each painted pixel on each frame. Native Godot surfaces share the final depth buffer. To keep a label or a live mirror in front of its backing, the final pass projects the local depth plane back to the centre of each output pixel. It uses the shallower slope on each axis and stops at depth extrema. This applies at native and reduced resolution. It does not blur the colour image.

When scaling a view, Godot projects onto the actual integer dimensions of the smaller texture. Aether uses those same dimensions for the camera rays, pixel offsets and previous view. For example, at two thirds of 1280 × 720, an 853 × 480 texture has a slightly narrower field than the final picture. Ignoring that difference can start rays behind a side wall. The `projection.gd` check moves past a wall at the edge of the frame. The wall stays lit and the rail keeps its shadow at both scales. The Godot integration sets `PaintedSurfaces::drawn_aspect` for this behavior. Other hosts retain the output aspect by default. Rebuild native clients with the matching header.

Leave clearance between the two surfaces. Godot uses two MSAA samples for native geometry and the resolved image has one depth per output pixel. Nearly coincident faces can still mix at steep angles. The `panels.gd` test slides a camera past a plate 2 mm in front of a wall and another 2 mm behind it, then repeats at a steeper angle with 4 mm of clearance. It checks both visible and hidden plates at both scales.

For custom materials, supply `view.look` as a callable taking the geometry node, surface index and material. Return a dictionary with the needed overrides. `color` and `glow` are linear colors. `texture` uses `turn` as UV scale and offset. `vertex_colors` accepts 1 for linear or 2 for sRGB. Other fields are `roughness`, `metallic`, `cutoff`, `colors`, `indices`, `casts` and `skip`. Return `dynamic = true` for a material that changes with the time of day and use `update_surface(material, values)` for color, glow, roughness and metallic changes. A shared dynamic material has one set of values.

For a detail texture over a painted base, supply `texture_mean` as the scan's neutral **linear** RGB Color and optionally `texture_strength` from 0 to 1. Ray hits multiply the base by `mix(1, sample / texture_mean, texture_strength)`. The neutral defaults to white, strength to 1, and each neutral component is limited to 0.003–1. Alpha cutouts retain their original coverage. To bound contrast in dark scans, set `texture_range = Vector2(.07, 3.15)`. Each channel of the ratio is clamped before mixing. The lower bound accepts 0–1 and the upper bound 1–16. With that range set, `texture_saturation` blends from luminance (0) to RGB (default 1). The import step applies this response in linear light before building the sRGB mips. It keeps alpha and uses a single texture lookup at each ray hit. Removing the range returns to the unconstrained ratio. While a normalized map is loading, the renderer can use its last one-pixel mip to preserve the average paint, including on dark surfaces. This requires the matching native library and a complete RGBA8 mip chain in memory.

Identical source, revision, cutoff and conversion settings share one upload. Supply an integer `texture_revision` in your material callback to keep the same upload when all its owners are refreshed together within one geometry pass. For immutable scans, use zero. For edits in place, increment the revision before calling `refresh` on the users. If you leave out the revision, refreshing the last user reads the source again. Images still retire when the last user leaves. Call `refresh` for image settings or UV changes as well. For a material marked `dynamic`, the image binding is shared by all its users and `update_surface` accepts live color, emission, metal and roughness changes without another upload.

Rays use interpolated UVs, filtered color and emission textures and alpha cutouts. A texture can be shared across instances. The last reference retires the native image and its material slot. Color images are read into RGBA8 with sRGB mips up to 4096 pixels on the longest side. For a custom material use `glow_texture` for an emissive image multiplied by the linear `glow` color. Set `view.emission_spill` to scale the light from emissive ray hits, including their reflections, without bleaching the visible artwork. Its default is 1. BaseMaterial3D supports [additive and multiplicative emission maps](https://docs.godotengine.org/en/latest/classes/class_basematerial3d.html#enum-basematerial3d-emissionoperator). Both channels share UV1. Refresh geometry after changing texture or cutoff.

Use `glow_vertex_colors = true` when the shader multiplies its emission by vertex RGB. Supply `vertex_colors = 1` (linear), `vertex_colors = 2` (sRGB), or a custom linear `colors` array. This multiplies the ray's linear glow by the interpolated vertex paint and optional emission map. Alpha still controls coverage independently. It also respects a MultiMesh instance tint. Leave this off for materials whose vertex paint only affects albedo.

Set `glow_lights = false` for a visible source already represented by a separate bulb. The surface stays visible in reflections without also contributing its emission to diffuse GI. Both choices belong to the material at registration. After changing either flag, refresh its geometry. You can switch a dynamic light on and off with `view.update_surface(material, {"glow": color})` without changing its paint, flags or mesh. Also update the shader's own emission for the primary view. Keep different schedules on distinct material instances.

The independent `paint.gd` fixture uses a single material across red and blue panes. It checks their mirror image, switches emission off and back on, compares painted light on a diffuse surface with the visible-only setting, then checks untinted emission. The view checks for the new `place_painted` native method before starting. The native library still accepts the original 11-value surface rows through `place`.

The primary metal response, leaf transmission and water ripples remain approximations. True transparency and overlays stay in Godot and may only receive sky light. Ray materials do not execute shader logic or read GPU-only canvas contents live. Alpha hash uses a 0.5 cutoff. The renderer can show the untextured material briefly while the first mip chain uploads.

### Polished reflections

With radiance on, a bright light reflected in wet paving or polished metal can break up into isolated dots. The reflection filter estimates the width of that reflection in pixels. For a narrow highlight it samples a fixed 3×3 area. Between roughness 0.10 and 0.35 it keeps four immediate neighbors and takes four samples farther out. Depth, slope, roughness and history limit how much each neighbor contributes. This pass runs on reflected light before compositing. It leaves the directly viewed artwork alone. A mirror at roughness 0.055 or below keeps its first sharp reflection. Rough surfaces seen in the mirror still use their own filter.

At thin edges or on bevels, a single ray can dominate a glossy reflection. Its estimated variance can be zero. The gather now uses the sum of the squared, normalized ray weights to identify these sparse samples. It estimates confidence from the compatible surface area, including rays that missed, so that rare samples of a small lamp keep their proper weight. Where the result blends rays and probes, disagreement between them also contributes to uncertainty. The ray count is unchanged.

The `narrow ceiling strip` case measures one-frame excursions while a camera travels along slats. It checks the center and edges of the highlight against a 256-sample path-traced reference. The `glossy reflection of a small lamp` case tracks brightness, frame-to-frame changes and the center of the reflection as the camera travels across a smooth floor. It checks six viewpoints against a 512-sample reference. Both run in `reflections.change`.

The `polished ground` case in `reflections.image` compares the reflected energy, peak and fine detail of a light strip with the filter on and off. It tests a mirror and a plate at roughness 0.092. Thin highlights may still sparkle as the camera moves, especially at reduced internal resolution.

### Local light response

The [Forward+ attenuation and cone response](https://github.com/godotengine/godot/blob/4.8-stable/servers/rendering/renderer_rd/shaders/scene_forward_lights_inc.glsl) and [light parameter conversion](https://github.com/godotengine/godot/blob/4.8-stable/servers/rendering/renderer_rd/storage_rd/light_storage.cpp) are the reference for Godot's regular energy units. The add-on uses the same falloff in direct lighting, GI and reflections. The emitter radius still limits the peak inside a source. Direct specular affects the highlight on the receiving surface. Indirect energy scales diffuse bounce in the irradiance cache. Reflections keep their own physically sampled light. Different BRDFs, sampling, custom shaders, physical light units, masks, projectors and shadow bias can give a different result in Godot.

`falloff.gd` photographs the same flat receiver in both renderers. It checks three distance exponents, two spotlight edges and a per-light specular change across the range of a short-throw lamp. An error at 0.51 metres is easy to miss when testing only street lamps several metres above the ground.

## Build, stage and test

From the Aether repository, use its normal Metal prerequisites and a godot-cpp checkout. The tested bindings are `godot-4.5-stable` with an arm64 release static library. The runtime is Godot 4.8. To build the small set of binding classes used by this extension and remove machine-specific paths from diagnostics, set `CPP` to the absolute path of the checkout. Match the macOS deployment target to Aether's build.

```sh
CPP=/path/to/godot-cpp
cmake -S "$CPP" -B "$CPP/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=26.0 \
    -DGODOTCPP_TARGET=template_release -DGODOTCPP_BUILD_PROFILE="$PWD/integrations/godot/profile.json" \
    -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$CPP=godot-cpp"
tools/heavy.sh cmake --build "$CPP/build" --parallel 5
cmake --preset release -DAETHER_GODOT="$CPP" \
    -DAETHER_GODOT_LIBRARY="$CPP/build/bin/libgodot-cpp.macos.template_release.arm64.a"
tools/heavy.sh cmake --build --preset release --target aether_godot --parallel 5
integrations/godot/stage.sh build/kit/addons/aether
integrations/godot/tests/run.sh
python3 integrations/godot/pack.py build/Aether-Godot.zip
unzip -q build/Aether-Godot.zip -d build/unpacked
AETHER_KIT_DIR="$PWD/build/unpacked/addons/aether" integrations/godot/tests/run.sh
```

To check the direct palette path on its own, run `AETHER_REQUIRE_NATIVE_PALETTES=1 AETHER_GODOT_TESTS=palette integrations/godot/tests/run.sh`. This compares joint values and captured shadows after a late skeleton modifier, changes the skin bind order, and exercises shared skins and recycled ownership slots. Omit `AETHER_REQUIRE_NATIVE_PALETTES` to also accept the packed fallback.

Run `AETHER_REQUIRE_NATIVE_FOLLOW=1 AETHER_GODOT_TESTS=follow integrations/godot/tests/run.sh` to compare the geometry filter with the script walk, including hidden motion, visibility ranges, material timing, owner replacement and captured shadows. Omit `AETHER_REQUIRE_NATIVE_FOLLOW` to also accept an older library.

The optional packaging command reads the local CMake build and its dependency sources. It adds this guide, license notices, a checkout ID and checksums. Use a fresh ZIP filename after building and testing. To verify the unpacked files, run `shasum -a 256 -c SHA256SUMS` in the extracted folder. Copy the entire `addons/aether` directory including the notices to the next project. Project-specific lighting choices stay in the game.

Staging expects a new directory and leaves an existing installation alone. Set `AETHER_BUILD` for an alternate build tree. The test creates a new game below `build/` and prints the path of its logs and real viewport PNGs at 960 × 600 or 1280 × 720. Results are independent of game assets. Set `GODOT_BIN` to override the executable. It requires a second display and runs one silent, unfocused window at a time with vsync disabled. The tests compare projected shadow patches and mirror colors, exercise live edits, check a custom light behind an occluder, reopen a view, check an enclosed lamp and compare masked and emissive decals. The moving-room check also measures changes on a glossy panel during ascent, descent and local-frame travel, including removal of the anchor.
