# Aether as an add-on for Godot

Godot keeps drawing the game with its own materials, but without light. Aether lights what Godot has painted, with rays against
the same meshes, and hands the picture back. Markers, labels and the user interface stay Godot's. Nothing in Godot is changed.

Works on macOS with Metal and Godot 4.8 (Forward+). Windows is not built and not tested.

## Build

    git clone --branch godot-4.5-stable https://github.com/godotengine/godot-cpp   # and build it
    cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release -DAETHER_GODOT=<godot-cpp> -DAETHER_GODOT_LIBRARY=<its static library>
    ninja -C build/release -j6 aether_godot aether_render_shaders

A game needs in `res://addons/aether/`: `addon/aether.gdextension`, `addon/aether_view.gd`, `bin/aether_godot.dylib`
(from `build/release/godot`) and `shaders/` (from `build/release/shaders`, with an empty `.gdignore`).

## Use

    var view := preload("res://addons/aether/aether_view.gd").new()
    view.environment = $WorldEnvironment.environment
    view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
    add_child(view)
    if not view.begin(camera): print(view.problem)
    ...
    view.end()      # everything is as before

`radiance` turns bounced light and reflections on, `scale` is the share of the picture's width and height that is drawn before
enlarging. A node's meta `aether` says how it is treated when the guess is wrong: `paint` (a lit surface), `behind` (backdrop),
`over` (a marker on top), `off`. `look` lets a game say what color rays find on its own shaders.

## Known limits

- Light given off counts only above a color of 1. Below that it is taken for the surface's color.
- Metals are lit as if they were not metal, though rays see their metal. Ripples of water do not bend reflections yet.
- Light does not pass through leaves: dense needles look darker than in Godot.
- See-through things are Godot's and get its sky light, but no lamps.
- Shaders that paint light themselves, such as cartoon shading in `light()`, lose that part.
