# Aether Engine: working rules

AI-native C++23 game engine. Top objective: real-time GI and reflections as close to Unreal's Lumen as possible
(Aether Radiance), driven entirely through a shared command API (MCP, CLI, native).

## Hard rules
1. **Clean room.** Never open, grep, list or copy anything under `/Users/Shared/Epic Games/UE_5.8/Engine/Source`,
   `Engine/Shaders`, or plugin `Source`/`Shaders` directories, nor UE source on GitHub or in reposts. Allowed:
   public docs, talks, papers, and images rendered by the installed editor.
2. **Only the lead starts Unreal**, without asking (the user's word, 2026-12-23). This Mac has 16 GB; Unreal runs alone.
3. **Heavy local work is serialized.** One full build or GPU benchmark at a time. Use `tools/heavy.sh <cmd>`.
   Limit build parallelism to 6 jobs.
4. **Only the lead pushes**, and only `main` to `origin` (github.com/letsdogoodstuff/aether, public, MIT; the user's word, 2026-12-24), after a
   version has passed its checks. Never force. What is committed is public: no keys, no addresses of computers, no bought assets.
5. **No unvalidated claims.** Label each statement measured (with command and output), sourced (with URL), or estimate.
   DX12 is "unvalidated" until run on Windows hardware.
6. **Never silently reduce quality.** Every capture and benchmark records render mode, internal and output
   resolution, and settings.
7. Shared interfaces (`docs/architecture/`, public engine headers) change only through the lead (main session).
8. Third-party code: record name, version, license and purpose in `docs/dependencies.md`.

## Progress updates
- Milestone: the lead sends the user images in the conversation (SendUserFile).
- Major milestone (end of a stage, or first working GI): also a video under 20 seconds.
- Use real engine output only. State render mode, internal and output resolution, and measured FPS. If a video was
  rendered offline rather than captured in real time, say so.

## Targets
- Dev and performance target: Mac mini M4, 10-core GPU, 16 GB, macOS 26. No M3 Max claims.
- `fast` mode: 60+ FPS at 1080p in typical scenes; default for development.
- `radiance` mode: full dynamic GI and RT reflections; goal 60 FPS at 1080p output, native and upscaled reported separately.
- Modes share scenes, materials and gameplay, and switch live at runtime.

## Stages
0 research and spikes; 1 programmable core; 2 raster base and Fast mode; 3 lighting proof (the lead decides, 2026-12-23);
4 full Radiance; 5 AI and gameplay; 6 Preview, Player, village demo; 7 DX12, WebGPU, Vulkan.

## Language and style
C++23, RAII, no raw owning pointers, no exceptions across module boundaries. Objective-C++ only inside the Metal
backend and macOS platform layer. No Swift, Qt or Electron.
