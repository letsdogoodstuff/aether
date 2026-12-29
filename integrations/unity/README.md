# Aether inside Unity (macOS, Metal)

A native plug-in that lets Aether draw a scene that lives in Unity. Unity keeps the game: objects, transforms, lights, camera,
materials, scripts and UI. Aether gets them each frame, draws with its own Metal 4 queue, and URP shows the picture under
Unity's UI. What it can and cannot do, and the times: `docs/research/aether-in-unity.md`.

It is a test, not a product, and not part of the engine's normal build. It needs the engine changes of the same patch series
(`Device::native_texture`, `native_event`, `wait_for_native`, `LiveRequest::target`, `LiveResult::done`).

## What is here

| File | What it is |
|---|---|
| `src/plugin.mm`, `include/aether_unity.h` | the plug-in: Unity's space and light units into ours, the ring of textures, the two events |
| `shaders/handover.slang` | only for the handover test: every pixel holds the frame's number |
| `host/host.mm` | `aether_unity_host` stands in for Unity: a queue of its own on the same device, no window, no Unity |
| `project/Assets/Scripts/Native.cs` | the C interface in C# |
| `project/Assets/Scripts/Bridge.cs` | reads mesh renderers, lights, camera and URP Lit values, and hands them over |
| `project/Assets/Scripts/AetherFeature.cs` | URP renderer feature: the two plug-in events and the blit of our picture |
| `project/Assets/Scripts/Room.cs`, `Runner.cs` | the test room from `room.txt`; phases, times and pictures from a plan |
| `tests/player.py`, `RoomCapture.cs` | verify the built player on a Unity render texture without opening a window |
| `project/Assets/Editor/Build.cs` | makes the whole project and the player from code |
| `plans/*.txt`, `room.txt`, `analyse.py` | the measurements |

Not here: Unity's plug-in headers and URP's source. Unity's licences allow their use with Unity only; the build finds the
headers in the installed editor.

## From nothing to the picture

Used with Unity 7000.0.0a23 (Apple silicon, with Mac build support), URP 17.7.0, macOS 26, Mac mini M4. Unity needs a
licence that works in batch mode. Use `tools/heavy.sh` for each of these, as Unity needs much memory.

1. The plug-in. `AETHER_UNITY_API` names the headers of another editor (`.../Unity.app/Contents/Resources/PluginAPI`).

       cmake --preset release -DAETHER_UNITY=ON
       ninja -C build/release aether_unity aether_unity_host

   This gives `build/release/unity/aether_unity.dylib` and the shaders in `build/release/shaders`.
2. The project, at any path that does not exist yet (about 1.1 GB, most of it Unity's Library), and its player.

       integrations/unity/make_project.sh build/release /path/to/project

   The script copies `project/` there, puts the dylib into `Assets/Plugins/macOS`, and runs `Build.All` in batch mode.
3. The pictures and times. The window opens on the first display (`MONITOR=2`: the second) and does not take the focus.

       integrations/unity/run.sh build/release /path/to/project integrations/unity/plans/room.txt /path/to/out

   `aether_still.png` is Aether's picture, `urp_still.png` URP's from the same camera, both 1920x1080.
4. Without Unity: `build/release/unity/aether_unity_host build/release/shaders integrations/unity/room.txt /path/to/out/ room,work=2,warm=4,seconds=6`.

## By hand, in a project that exists

- `Assets/Plugins/macOS/aether_unity.dylib`: platform macOS, CPU ARM64, **Load on startup** on, editor off (untested there).
- `Assets/Scripts`: `Native.cs`, `Bridge.cs`, `AetherFeature.cs`. **Allow unsafe code** on.
- Player: graphics API Metal only, colour space Linear.
- URP renderer asset: add `AetherFeature`. The camera that shows Aether needs culling mask 0, MSAA, HDR, shadows and
  post-processing off, or URP draws for nothing.
- Meshes must be readable (`mesh.vertices` is used). Give the shader directory to `Native.Start`.
- Each frame, in `LateUpdate`: `AetherFeature.Number = ++number`, then `Bridge.Frame(number, camera, cut)`.
  `Runner.cs` shows the order, and how the ring of textures becomes `RTHandle`s.
- This measurement plug-in retains frame records until `Native.WriteTimes(path)` drains them. Use finite phases
  as in the example and drain records between runs. This waits for pending frames.
- To restart, disable the feature, drain pending callbacks and release the external texture handles before `Native.Stop()`.
  Start again, wrap the new ring, call `Bridge.Collect()`, then send options and style for the new session.
  The native host accepts `restart=1` on a phase to check this lifecycle. Include `retry=1` to first try a missing
  shader directory and check recovery from the expected error.

## Stylized lighting

The native renderer owns the lighting response. It applies to the meshes that `Bridge` sends to Aether.
The default is realistic. Use the same `Native.Options` as before to choose radiance, resolution, tone curve and exposure.
After `Native.Start`, set a style before sending the next frame. For example, keep bounced light and the automatic reflection
quality with `radiance = 1` and the following settings.

```csharp
Native.Set(new Native.Options {
    work = 2, events = 1, radiance = 1, resolutionScale = 1, look = 0, exposure = 1
});
var paint = Native.Stylized(1f);
paint.bands = 4;
paint.shadowColor = new UnityEngine.Vector3(0.52f, 0.75f, 1.08f);
if (!Native.SetStyle(paint)) throw new System.ArgumentException("Invalid Aether lighting style");
// To return to realistic lighting later, call Native.SetStyle(Native.DefaultStyle).
```

`Native.Stylized(resolutionScale)` selects the same defaults as the Godot bridge. Recompute it when quality changes.
At native resolution (scale ≥ 0.999), reflection detail is 0.46 to retain glossy surfaces such as polished metal.
Reduced scales use 0 to save the traced reflection pass. Fast has no radiance path. For a manual override, set
`paint.reflectionDetail` after choosing a scale. The lower-level `Native.DefaultStyle` and C ABI defaults are realistic
with reflection detail 0. Merely changing their enabled flag requests the local lighting fallback at any scale.

| C# field | Range | Effect |
|---|---|---|
| `enabled`, `bands` | 0 or 1, 2–8 | Select the style and the number of diffuse steps |
| `shadowColor`, `hazeColor` | 0–2 per channel | Linear RGB multipliers for shade and distance |
| `shadowStrength`, `haze` | 0–1 | Shade tint and steps, distant colouring |
| `bounceSaturation`, `bounceStrength` | 0–2 | Colour and weight of returning light |
| `highlightSoftness` | 0–1 | Compress bright direct highlights |
| `reflectionDetail` | 0–1 | In radiance mode, start with local light and trace reflections on increasingly rough surfaces |
| `spill` | 0–3 | Emissive surfaces in secondary rays |

The style functions use the separate `AetherStyleV1` ABI. Existing calls to `aether_set_options` stay binary compatible.
The renderer supplies defaults. Non-finite values and out-of-range inputs are rejected and the last valid settings remain active.
Each submitted frame keeps its own style, so an edit cannot recolour a frame already in the queue.
The standalone room is a material and lighting test. It has no character shader or simulated ink outlines.
The example bridge collects readable static meshes and URP Lit colour, metallic, smoothness and emission values.
Textures, skinned meshes, transparency and custom shader code are outside its coverage.

## Check the built player offscreen

After the native and Unity builds above, run this against a fresh output path.

```sh
tools/heavy.sh python3 integrations/unity/tests/player.py build/release /path/to/project /path/to/out
```

The test runs the [Unity batch player](https://docs.unity.com/en-us/engine/7000.0/manual/unity-editor/command-line-arguments/player)
with Metal enabled. This fixture omits Unity audio. The batch player only runs script updates by default, so each frame
explicitly submits one URP camera request to a 1920 × 1080 texture without the screen overlay. With no presentation
step, this path defaults to `split=1` to flush the previous Metal command buffer.
After each still phase, the test reads the camera texture **after Unity's blit**. It checks that enabling the style changes the
image and both returning to realistic and restarting restore a similar picture. It also checks invalid style inputs and the frame numbers at five
points in the renderer's handover test. See `plans/stylized.txt` for every phase and override.

The output includes nine PNG files, `player.log`, frame records in CSV and a `report.json` with hashes, settings, timings
and peak resident memory for the whole player run. Each measurement's Unix timestamps in milliseconds let you compare
the measured interval with `tools/memwatch.cpp` samples, excluding warmup and readback.
The moving series alternate three runs each at native resolution with the same room, moving box, radiance and exposure.
`original` is realistic, `paint` is the automatic Full style and `local` is a deliberate override of reflection detail to 0.
The corresponding stills are `realistic`, `stylized` and `matte`. The `custom` still requests detail 1 and other artistic
overrides. `fast` and `balanced` render at 1280 × 720 internally. The test also checks that the green pillar, red wall and
sky appear at their intended positions in the final texture, and that the metal sphere shows the window when traced
reflections are enabled. Offscreen wall times exclude display presentation and the
Unity overlay. The separate `run.sh` path above exercises a visible player and its UI.

## How the two queues stay in order

Two `MTLSharedEvent`s and no CPU wait. Unity's command buffer waits for the value that our submission signals; our queue waits
until Unity's commands that read a texture are through before it draws into that texture again. Three textures, at most two
pictures of ours under way. `split=1` ends Unity's command buffer before the wait, so that what Unity recorded before can run
beside ours: a handover in the middle of a frame, which the second way in the research document needs.

Two traps that cost us time: a completion block must not hold a reference to the event function's stack, and `aether_stop`
must signal the host's event itself, since Unity will not read the last texture any more.

## Limits

Only URP Lit's colour, metallic, smoothness and emission numbers, no textures; mesh renderers present at the start; no skinned
figures, transparency, particles, terrain, `Graphics.RenderMesh*`, area lights or fog; one camera; fixed 1920x1080.
Windows: none of this runs, as Aether has no Direct3D 12 backend.
