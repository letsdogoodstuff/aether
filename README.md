# Aether

A game engine in C++23 with real-time global illumination, made to be driven by an AI.

![A small village square with a fountain in low evening sun, long shadows across the ground](docs/images/village-evening.jpg)
![The same square at night, lit by four lamps that glow and light up the houses](docs/images/village-night.jpg)
<sub>Drawn by Aether in `radiance` mode at 1920×1080, as still pictures (256 frames averaged). A test scene made of simple shapes, with nothing about the light adjusted by hand but the sun's height.</sub>

## What it is

- **Light like in the big engines, by default.** Light bounces, glows from lamps and flames, and shows up in reflections, all of it live: nothing is baked, and everything may move.
  The aim is to come as close as possible to Unreal Engine's Lumen, in every new scene, without anyone adjusting anything.
- **Made for AI first.** There is no editor to click in. Everything the engine can do is a command, and an AI uses the same commands as a person at the terminal: build a scene, run it for
  exactly 60 ticks, look at a picture, change something, undo it. An [MCP](https://modelcontextprotocol.io) server is built in.
- **Two modes, one switch.** `radiance` has the full light; `fast` is for quick work and slower machines. Same scene, same game, switched while it runs.
- **Games in C++, changed while they run.** Save a file, and a second or two later the running game has the new code. A mistake leaves the old code at work; a crash takes the game
  back a few seconds instead of ending it. Menus and small scripts are in TypeScript. The same inputs give the same run.

## Where it stands

Aether is young: work began in December 2026, and it changes every day. It is developed on a Mac mini M4, which is also what its speed is measured on.

| | |
|---|---|
| macOS on Apple silicon (Metal) | Works. Developed and tested here |
| Windows (Direct3D 12) | In progress. Draws and plays on our test machine. Microsoft's validation layer found one kind of error; its fix has not been checked there yet. Games in C++ and the guard against crashes are written for it and have never run there |
| Linux, consoles, phones, the web | Not there |
| **Works** | Bounced light and reflections, sky, clouds, fog, water, glass, particles, physics, figures with animation, sound, navigation, text and menus, saved games, playing together over a network (tried on one computer so far), games in C++, export as an app |
| **Missing** | 2D, large open worlds, a visual editor |

Measured on the Mac mini M4 (10-core GPU, 16 GB): this village by day, `radiance` mode at 1920×1080, takes 15.0 ms per picture on the GPU, and 9.7 ms when it is drawn at 1280×720 and scaled up.
Heavier scenes with many lamps take more. How it was measured is in [docs/architecture/overview.md](docs/architecture/overview.md).

## Build it

You need a Mac with Apple silicon, macOS 26, Xcode with its Metal toolchain (`xcodebuild -downloadComponent MetalToolchain`), and CMake 3.30 or newer with Ninja (`brew install cmake ninja`).

```sh
git clone https://github.com/letsdogoodstuff/aether.git
cd aether
cmake --preset release
cmake --build --preset release
```

The first `cmake` line downloads the libraries that Aether uses.

## Try it

```sh
build/release/bin/aether new ../my-game
build/release/bin/aether run --project ../my-game --play --mode radiance
```

That opens a window with a small world to walk around in. To let an AI work on it, open the folder `my-game` with an AI tool that knows MCP, such as Claude Code: the project brings its own
`.mcp.json`, and `AGENTS.md` tells the AI how everything works. By hand it goes like this, in the folder
`my-game` while the engine runs, with `aether/build/release/bin` in your `PATH`:

```sh
aether call capture '{"width":960,"height":540,"name":"look","settings":{"mode":"radiance"}}'
aether describe                 # every command and component
aether export --out build       # the game as an app of its own
```

## Use the light in Godot

Aether's light also runs as an add-on inside [Godot](https://godotengine.org) 4.8, without changing Godot: the game keeps its scenes, materials and menus, and one switch changes between
Godot's light and Aether's. It works on macOS with Apple silicon and Godot's Forward+ renderer; Windows is not built yet. How to build, install and use it, and what it cannot do:
[integrations/godot/README.md](integrations/godot/README.md).

## Find your way around

| Folder | What is in it |
|---|---|
| `engine/` | The engine, one folder per part: `rhi` (Metal, Direct3D 12), `render`, `radiance` (the light), `nexus` (the commands), and so on |
| `shaders/` | All shaders, in [Slang](https://shader-slang.org) |
| `docs/architecture/` | How each part works, with what was measured |
| `docs/scripting/` | Example scripts, and the types of everything a script can use |
| `docs/research/` | What we read before building, with sources |
| `docs/backlog.md` | What is done and what comes next |
| `tests/` | The tests; `ctest --preset release` runs them |

## Licence

Aether is under the [MIT licence](LICENSE). The libraries it uses have their own, listed in [docs/dependencies.md](docs/dependencies.md).

Aether has no connection to Epic Games. Unreal Engine and Lumen are Epic's names, used here only to say what we measure ourselves against. Aether contains none of Unreal's source code: it is built from
public papers, talks and documentation, and from looking at pictures.
