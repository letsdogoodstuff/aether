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
