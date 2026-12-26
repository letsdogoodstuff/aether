# Aether inside Unity: what works, what it costs, what it would take

Date: 2026-12-23. Machine: Mac mini M4, 10-core GPU, 16 GB, macOS 26. Unity 7000.0.0a23, URP 17.7.0, Metal, standalone player. Engine for the numbers:
e48ec81. The code in `integrations/unity` was built and shown on 3f31a38, where bounce light is a little darker (8-bit values up to 4 %).

**Labels.** **[M]** measured here. **[S]** sourced. **[C]** read in code: ours, Unity's package, the game's project. **[E]** estimate.

## 1. Answer

- **Way A, "Aether draws, Unity runs the game", works** [M]: same process, same `MTLDevice` object, two queues, no stall.
- **Way B, "Unity draws, Aether adds the light", is not built.** Only the handover in the middle of a frame that it needs was tried, and works [M].
- A game with shaders of its own needs B, as in A each of them would have to be written again for Aether.
- **On Windows nothing of this runs.** On that day Aether had no Direct3D 12 backend; section 8 has what changed since.

## 2. What was measured

**Order of the two queues** [M]. `plans/handover.txt`, 1920x1080, 100 Hz display. Our queue wrote the frame's number, Unity's read it back.

| | Result |
|---|---|
| Wrong pictures with the two events | 0 of 864 in Unity, 0 of 44,223 in the stand-in host |
| Control without the events | 431 of 431 wrong |
| CPU for the handover, render thread | 0.013 to 0.017 ms per frame |
| Whole frame, nothing handed over, then with a trivial picture of ours | 0.90 and 0.95 ms, then 1.07 and 1.17 ms |
| The same with 9 ms of GPU work of ours, without events, then with them | 9.38 ms, then 9.21 and 9.29 ms |
| Frames over 15 ms at the display's clock | none 0 of 495, light 1 of 492, heavy 5 of 489 |

**The room** [M]. Red wall, sun through a window, one lamp, one moving box, 13 objects. 1920x1080 output, no upscaling except where stated. URP:
Forward+, HDR, 4x MSAA, SSAO, soft shadows (high, 4096), flat ambient light. Aether: `radiance` mode, linear tone curve, bloom, vignette and local
exposure off, so that both pictures have the same curve. Time is from frame to frame, without vsync.

| | Mean per frame, each phase | Median | CPU memory traffic (median, highest) |
|---|---|---|---|
| URP alone | 2.32, 2.34, 2.35 ms | 2.28 ms | 6.4 to 8.2, 13.5 GB/s, probably its own, at 430 frames/s |
| **Way A, `radiance`, native 1080p** | **18.36, 18.30, 18.37 ms (54.5 FPS)** | 18.04 ms | 2.1 to 2.7, 7.1 GB/s |
| Way A, `radiance`, internal scale 0.67 | 11.08 ms (90 FPS) | 10.88 ms | 2.7, 6.0 GB/s |
| The same picture without Unity (stand-in host), native | 17.95, 17.81 ms | 17.6 ms | 0.9 to 2.0, 7.3 GB/s |

Alone in the queue, 6 to 8 s per phase. Unity around it costs about 0.5 ms; native `radiance` misses 60 FPS here with or without Unity. Handing the
scene over took the main thread 0.006 to 0.07 ms.

**The two pictures.** URP's ambient light is one flat colour; Aether has the red wall's light on floor and ceiling, dark corners where little light
arrives, and the room in the metal ball. A thin bright line on the floor is right: a sliver of the sun passes between the window's edge and the white
box. Computed from `room.txt` alone, 10 to 20 % of the sun's disc is visible there, on exactly Aether's rows [M].

**A fault of ours** [M]: 3 or 4 black pixels at the foot of the ball, near (1334, 848). The mirrored light there is exactly 0. They come with Unity's
sphere of 768 triangles that just touches the floor, also without Unity and in the still capture path; they go if the ball is 2 mm higher or finer.
All those rays hit the floor below the ball. The code leaves out rays whose hit has no known light yet, which would explain it [C]; not proven.

## 3. Way A: Aether draws everything

Unity hands over each frame: transform, mesh, submesh and surface of every renderer, lights, camera, sky colour; once per mesh: positions, normals,
indices. Aether returns a picture; Unity's camera draws nothing but it and the UI. Not covered by the test: textures, transparency, skinned figures,
particles, terrain, text in the scene, fog, several cameras, picking by depth. A custom shader does not carry over at all.

## 4. Way B: Unity draws, Aether adds the light

A frame would go like this. **Unity**: depth and normals of all solid things, motion vectors, shadows. **Aether**: from these and its own copy of the
scene for rays, the light that arrives at each pixel from other surfaces, and what smooth surfaces mirror. **Unity**: draws everything with its own
shaders, which take our two textures in place of the ambient light and the reflection probe; then transparent things, effects, UI.

| Needed each frame, besides lights, camera and transforms | From where in URP 17.7 [C] | State |
|---|---|---|
| Depth | `cameraDepthTexture`, prepass, reversed as ours | there, never multisampled |
| Normals | `cameraNormalsTexture`, smoothness in alpha if asked for | there; ours are packed with an instance number, so a small conversion pass |
| Motion | `motionVectorColor` | there for objects; not for what a vertex shader moves unless it writes them |
| Albedo, reflectance of the pixel | not needed: the surface's own shader applies them to our light | - |
| Colour of each surface **for rays** | not there: a shader graph's colour exists only on Unity's side | bake its Meta pass once per material, or one mean colour |
| Meshes for rays | renderers as in A; what code draws (`Graphics.RenderMesh*`) must be handed over by that code | open |

- **The socket.** URP has it for its own GI [C]: keyword `_SCREEN_SPACE_IRRADIANCE` with `_ScreenSpaceIrradiance`, and `_SCREEN_SPACE_REFLECTION` with
  `_ScreenSpaceReflectionTexture`. The texture slots are internal to URP, so the plug-in's C# needs an assembly reference file (`.asmref`) into URP,
  and may break with a URP update. Shader Graph's Lit target reads them already [S:
  docs.unity.com/en-us/engine/7000.0/manual/lighting-overview/lighting/surface-cache-gi/custom-shader.md]. A shader in code needs both keywords,
  `SAMPLE_GI` with the four arguments of URP 17.7, and the reflection wherever it does its own lighting.
- **4x MSAA.** The prepass has one sample per pixel, the drawing four. At a silhouette all samples load the light of one of the two surfaces, so a
  wrong fringe one pixel wide is expected [E]. Ways out: choose among neighbours by depth, or TAA in place of MSAA.
- **What cannot work, or only roughly**: transparent things get no such light (URP gives them the ambient probe) [C]; foliage that bends in the vertex
  shader is lit on screen but stands still for rays, and leaves trails if it writes no motion vectors [E]; skinned figures need their posed vertices
  copied into our ray scene each frame, from `SkinnedMeshRenderer.GetVertexBuffer()` [S:
  docs.unity.com/en-us/engine/current/script-reference/unityengine/skinnedmeshrenderer/getvertexbuffer]; colours that a shader changes with time do
  not reach the rays.
- **What Aether must open up** [C]: import of a foreign texture into the RHI; an entry that records only the ray scene, GI and reflections from given
  surfaces, without our raster passes; a conversion pass for normals, motion and roughness. [E] a few hundred lines.
- **Cost** [E], from Aether's own pass times in the same room at native 1080p [M: passes summed; a whole frame alone takes 18.8 to 19.0 ms, without
  reflections 12.9 to 13.0]: GI 5.9 to 6.3 ms, reflections 5.5 to 5.6, ray scene 0.1. B adds these to URP's own frame, 2.3 ms here, and drops Aether's
  direct light, composition and tone map (4.7 ms). That makes about **14 to 16 ms for B against 18.4 measured for A**, and 8.5 to 10 without
  reflections. A real game's own URP frame is longer.
- **The test that would settle B**: the same room, Unity's prepass into `RealtimeGi`, the result into the socket, 4x MSAA on, with one Shader Graph
  surface coloured by its Meta pass, one instanced draw from code and one wind shader; picture and time against A's.

## 5. What each way would need for the user's game (read, not run [C]: 25 shaders in code, 49 shader graphs, 4x MSAA, much drawn from code)

- **A**: all of those shaders written again, plus everything in "not covered" above. Not advisable.
- **B**: the plug-in, about 5 C# files, 1 `.asmref`, one renderer feature; settings: depth-normals prepass and motion vectors on, meshes readable.
  **Shaders have to be touched.** Three shared forward passes, behind five of the solid shaders, have a place for the bounce light, but call
  `SAMPLE_GI` with two arguments where the project's URP takes four, so they should fail to compile once the keyword is on (not tried). Terrain and
  two plant shaders need the place, one of them a depth-normals pass too. None declares the reflection keyword, and the game's own lighting functions
  never read URP's reflections, so ours need a line there. These functions also tint the ambient light, and would tint ours. Code that draws instances
  must pass them to the plug-in as well. Transparent, sky and overlay shaders stay.
- URP's own Surface Cache GI uses the same socket, runs on Windows, and gives bounce light but no reflections [S:
  docs.unity.com/en-us/engine/7000.0/manual/lighting-overview/direct-and-indirect-lighting/lightmapping/surface-cache-gi-introduction.md]. It threw an
  exception every frame in our player, cause unknown, so there is **no comparison with it**.

## 6. Untested, and Windows

Untested: way B as a whole, the editor's Game view, several cameras, resizing, large scenes, long runs. Windows would need a Direct3D 12 backend with
ray tracing in Aether and a device taken from Unity. Unity's header `IUnityGraphicsD3D12.h` offers the device, the queue on the submission thread, a
frame fence and resource states [S], so the same pattern looks possible [E]. The C# side and changes to shaders would carry over, the Metal half not.

## 7. Godot: sourced, not tried (pages under docs.godotengine.org/en/stable)

Godot's Forward+ renderer runs on Metal [S: tutorials/rendering/renderers.html], and a plug-in can ask `RenderingDevice.get_driver_resource` for the
`MTLDevice` and the `MTLCommandQueue` [S: classes/class_renderingdevice.html]. A `CompositorEffect` gets a place in the frame: its callback runs on
the render thread, before or after the solid things, before or after the transparent ones, and can ask for normals with roughness and for motion
vectors [S: classes/class_compositoreffect.html]. So much of the plug-in should carry over [E]. Two gaps: for textures the reference names handles for
Vulkan and Direct3D 12 but **none for Metal**, and `texture_create_from_extension` speaks of a `VkImage` [S: the same page]; and we found no
documented way to put a wait into the command buffer that Godot is recording, which the order of the queues rests on. For way B we found no documented
socket for bounce light in the shaders. First test: does `texture_create_from_extension` take a Metal texture?

## 8. What changed by December 25 (read, not run)

Read on 93bbafc, in URP 17.7.0 and in Unity's plug-in header. **Nothing in this section was run: there is no picture and no time of way B**, and its
cost in section 4 is still an estimate. Way B was not built further. Code for it was begun; it was never linked or run, and it is not in this
repository.

**On Metal, way B needs no change of a shared header** [C]. This replaces "What Aether must open up" in section 4.

- **The libraries can be called directly.** `RtScene`, `RealtimeGi` and `Reflections` (`engine/radiance/rt_scene`, `realtime`, `reflections`) have
  public headers of their own and need no renderer: they take five textures (`GiSurfaces`: depth, normal, albedo, roughness with metallic, motion), a
  `GiView`, and lists of meshes, materials, instances and lights.
- **A small compute pass takes the place of importing foreign textures.** In Unity's own command buffer it reads the prepass and writes our formats
  into textures of ours, which `Device::native_texture` gives out. A second one writes the result, divided by the nits that stand for 1, and enlarged
  by depth and normal if our part is smaller, into two half-float textures made on Unity's device.
- **Order in the frame**: one plug-in event after the prepass. Convert; signal; commit Unity's buffer; our queue waits (`wait_for_native`), updates
  the ray scene, records GI and reflections; Unity's next buffer waits for `native_event`. It is the handover that section 2 measured.
- **On Unity's side one `.asmref`** that names `Unity.RenderPipelines.Universal.Runtime`, and a few lines behind it, for what URP keeps internal:
  `irradianceTexture` and `ssrTexture` of `UniversalResourceData`, `writesSmoothnessToDepthNormalsAlpha`, and the camera's jitter.

What else such a plug-in has to know [C]:

- The prepass has **no metallic** and no albedo. A constant for each should do [E], as each surface applies its own to our light.
- **URP leaves both keywords out of a player** unless a renderer of the URP asset has its Surface Cache GI and its Screen Space Reflection feature
  (`ShaderBuildPreprocessor.cs`). A second renderer with both, which no camera uses, should keep them [E].
- `_ScreenSpaceReflectionParam.x` scales the reflection, and y and z fade it by smoothness: the plug-in has to set them.
- URP's SSAO darkens indirect light, so ours would be darkened twice: off.
- With URP's temporal anti-aliasing the prepass is jittered, and our `GiView::jitter` has to say so. URP allows it only without MSAA, so the wrong
  fringe that section 4 expects should not arise there [E].

**Windows.** Aether has a Direct3D 12 backend now; it has run on one PC and counts as unvalidated (`docs/architecture/rhi.md`). It has the same three
hooks (`engine/rhi/src/d3d12/device.cpp`): `native_texture` gives an `ID3D12Resource*`, `native_event` an `ID3D12Fence*`, `wait_for_native` waits on
the queue [C].

- Direct3D 12 has one device per GPU in a process; whoever asks again gets the same [S:
  learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-d3d12createdevice]. So textures and fences should need no sharing, as on Metal [E].
- Unity calls an event with `kUnityD3D12GraphicsQueueAccess_Allow` on its submission thread, where `GetCommandQueue` may be used;
  `kUnityD3D12EventConfigFlag_FlushCommandBuffers` submits what was recorded before [C]. So signal, our work and wait in the middle of a frame look
  possible [E]. Unity's own list is closed to such an event, so the two compute passes need lists of their own, and their shaders HLSL.
- Between Unity's resource states and our enhanced barriers a texture has to be in the common state [S:
  microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html].
- **Open**: our backend picks the GPU by itself, so on a PC with two `DeviceDesc` needs a field for Unity's, a change of a shared header. And it asks
  for feature level 12_2, shader model 6.8 and enhanced barriers, with the Agility SDK beside the program. Only a program can ask for that SDK, here
  Unity's player; which version Unity brings was not found.
