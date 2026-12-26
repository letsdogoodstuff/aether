# Working on this Aether game

Aether is a game engine that you drive with commands. A running engine holds the scene; you change it, run it, and look at
pictures of it. There is no editor to click in.

## The project
- `main.scene`: the world (entities with components). Opened when an engine starts here. Change it with commands, not by hand.
- `scripts/*.ts`: game logic. `aether.d.ts` declares everything a script has.
- `input.json`: what keyboard, mouse and gamepad do. `.mcp.json`: starts the tools. `.aether/`: engine's own, captures in it.
- Models (`.glb`, `.gltf`), images and sounds (`.wav`, `.ogg`, `.mp3`, `.flac`): anywhere in the folder.
  Built-in sounds need no file: `asset:step`, `hit`, `door`, `coin`, `click`, `whoosh`, `explosion`, `fire` (loop it).

## Giving commands
With MCP: the `aether_*` tools; `aether_command` runs any command by name. Without: `aether run --headless --mute &` in this
folder, then `aether call <command> '<json>'`, as the examples do. A person plays with `aether run --play --mode radiance`
(a window; `--mode fast` is quicker, `--mute` silent). `aether describe` lists commands and components,
`aether describe <name>` their arguments, fields, units and defaults. `scene.query` lists what there is, `entity.patch`
changes fields, `scene.apply` does many changes, all or nothing. Changes to the scene are undoable (`txn.undo`).

## The loop
```sh
aether call scene.apply '{"ops":[{"op":"create","path":"/crate","set":{"Transform":{"position":[2,2,0]},"MeshRenderer":{"mesh":"asset:box"},"Material":{"base_color":{"srgb":"#8a5a2b"}},"Collider":{},"RigidBody":{}}}]}'
aether call sim.step '{"ticks":60,"watch":[{"entity":"/crate","component":"Transform","field":"position"}]}'
aether call script.status
aether call capture '{"width":960,"height":540,"name":"look"}'
aether call game.restart
aether call sim.reset
aether call scene.save
```
- `sim.step` runs exactly N ticks of 1/60 s and pauses. `watch` returns values after every tick, `"times":true` what each
  tick cost. The run is a copy: `sim.reset` discards it, the scene is untouched.
- `game.restart` goes back to the run's first tick (a script may call it: `aether.call("game.restart")`).
- More than one scene: a script calls `game.load_level("cave", { coins: 3 })`; when the tick is over the run goes on in
  `cave.scene`, whose scripts read `game.carried`. Saved games keep the scene. `sim.reset` goes back to the authored one;
  edits made meanwhile are of the authored scene and do not show in the level.
  `game.restart` begins the game anew, in the first scene; "try this level again" is `game.load_level` with the same
  path and value. Sounds stop at a change of level; music goes on if each level starts it with
  `aether.call("audio.play", { clip, loop: true, keep: true })`.
  Other music: `audio.stop` with `kept: true`, then `audio.play` with `keep: true`.
- Several players: `network.json` `{"enabled": true}`, `net.host()`, `net.join("host:port", {code})`, `net.send`, `on_net`.
  The host shows `net.code()` in `ui()`; it runs the game, players send what they want done. A replay needs nobody.
- A "Quit" button calls `aether.call("game.quit")`: the exported game ends. Under `aether run` only the run stops.
- `capture` writes `.aether/captures/<name>.final.png`: open it and look. It shows the run while there is one
  (`"world":"authored"`: the scene). `"settings":{"mode":"radiance"}` adds bounced light and reflections.
- `script.status` says which scripts are switched off and why; `log.query` has what they printed.
- The same inputs give the same run: `sim.recording` returns them, `sim.input` takes `{"runs":...}` back.
- Nothing is on disk until `scene.save`. `game.save` `{"slot":"one"}` keeps a running game, `game.load` puts it back.

## Units and axes
Metres, seconds, kilograms. Y is up. Forward for cameras and spot, rect and sun lights is their -Z; a figure's front is +Z.
Rotations: `{"deg":[x,y,z]}` or a quaternion `[x,y,z,w]`. `{"deg":[-90,0,0]}` points a light straight down.
Colours are linear `[r,g,b]` or `{"srgb":"#ffb070"}`. Built-in meshes `asset:box`, `sphere`, `plane`, `cylinder`, `cone`,
`capsule` are 1 m (the capsule 0.5 across), so `Transform.scale` is the size in metres. A child's Transform is relative to its parent.

## Solid things and walking
Only what has a `Collider` is solid (the `/floor` of a new scene is); its box fits the built-in meshes and follows the
scale. `RigidBody` makes it fall.
A figure has a `CharacterController` (its position is the middle: 0.9 for a 1.8 m figure on the ground) and is moved by
`sim.move` (velocity, jump) or `nav.go`, which finds its way on the colliders (no build step) and turns the figure's
front to where it goes (`turn`, degrees a second; 0: off).
```sh
aether call sim.step '{"ticks":1}'
aether call nav.go '{"entity":"/player","to":[4,0,-3]}'
aether call sim.step '{"ticks":200}'
aether call nav.state
aether call sim.reset
```

## Models
The file must be in the project; placing it imports it. `collider` is `"box"` (fitted to it), `"mesh"` (its triangles,
for what stands still) or left out (not solid). The answer gives its `bounds` in metres (as `scene.query` can).
```sh
aether call assets.instantiate '{"asset":"models/thing.glb","name":"thing","position":[-2,0,0],"collider":"box"}'
```

## Light
A `DirectionalLight` (`/sun`, about 100000 lux) also makes the sky; nothing else is needed outdoors. For a dark place set
its `lux` to 0. Exposure follows the light by itself. Starting values: candle 12 lm, torch 600 lm, room lamp 800 lm,
a window as `RectLight` of 3000 cd/m2 by day with automatic exposure (at night, or beside torches
at a fixed exposure, about 20), a flame as `Material.emissive_nits` 5000. Emissive surfaces and bounced light
light a room in radiance mode only. A room is boxes for floor, walls and roof; give the walls and roof that stand
between the camera and the room `MeshRenderer.camera_visible` false, so that it looks in and they still block light.
Rings under figures, outlines, guides and grids get `MeshRenderer.light_visible` false: seen, but no shadow and no reflection.
`Material.unlit` shows its colour as it is, day and night. `MeshRenderer.backdrop` true: behind everything, around the camera.
```sh
aether call scene.apply '{"ops":[{"op":"create","path":"/torch","set":{"Transform":{"position":[1,2,-1]},"PointLight":{"color":{"srgb":"#ff9a45"},"lumens":600,"range":12}}},{"op":"create","path":"/window","set":{"Transform":{"position":[0,1.5,-3],"rotation":{"deg":[0,180,0]}},"RectLight":{"nits":3000,"width":1,"height":1.2}}}]}'
```
`Particles` are for embers, drops, dust and leaves; they move while the simulation runs.
```sh
aether call scene.apply '{"ops":[{"op":"create","path":"/embers","set":{"Transform":{"position":[1,2,-1]},"Particles":{"rate":30,"lifetime":1.5,"velocity":[0,0.8,0],"spread":{"deg":20},"gravity":-0.1,"size":0.02,"color":{"srgb":"#ff8a30"},"emissive_nits":4000}}}]}'
```
A dungeon below a landscape at night: under a sky night is shown darker than day; `Camera.night_darkness` 0 stops that.
```sh
aether call entity.patch '{"entity":"/camera","patch":{"Camera":{"night_darkness":0}}}'
```

## Scripts
A script is put on an entity (`Script.file`) and runs while the simulation does: `update(dt)` each tick, also `start`,
`on_enter` and `on_leave` (a `Collider` with `sensor`), `on_message`, `on_arrive`. `aether.d.ts` has the rest; `params`
are set per entity (see `scripts/walk.ts`). The command that puts a script on answers with warnings for a missing file or a
mistake, with file and line; `sim.step` takes `actions` and returns `log`, what scripts printed, and `broke`, those that failed.
A script may have methods of its own beside these, called as `this.strike()`, with the types of their arguments said.
```ts
// scripts/door.ts
export default script({
  state: { open: false },
  update() {
    // A key: the actions of input.json. pressed is true for one tick.
    if (this.input.pressed("interact")) {
      this.state.open = !this.state.open;
      // A sound at this entity: built in, or a file of the project.
      this.entity.play("asset:door", { volume: 0.8 });
      // A message: entity.send to one, scene.send to all.
      scene.send("door", { open: this.state.open });
    }
  },
});
```
```ts
// scripts/bell.ts
export default script({
  on_message(name, data) {
    if (name === "door") console.log(`the door is open: ${data.open}`);
  },
});
```
```sh
aether call scene.apply '{"ops":[{"op":"create","path":"/door","set":{"Transform":{"position":[-3,1,-3]},"MeshRenderer":{"mesh":"asset:box"},"Script":{"file":"scripts/door.ts"}}},{"op":"create","path":"/bell","set":{"Transform":{},"Script":{"file":"scripts/bell.ts"}}}]}'
aether call script.check
aether call sim.input '{"actions":{"interact":true},"ticks":1}'
aether call sim.step '{"ticks":30}'
aether call log.query '{"category":"script"}'
aether call sim.reset
```
`sim.input` sets actions for coming ticks and `sim.step` runs them (`{"move":[0,1]}` walks forward). A new action: add `"actions":{"wave":{"keys":["G"],"pad":["b"]}}` to `input.json`.

## Animation and sound
An animated model's script hears `on_message("strike")` when its clip passes the second named in `Animator.events`. To strike while walking, give `animator.play` a `layer` (0 to 3) and `from` (a joint, such as spine): that clip moves it and all below, over the other; `sim.animation` lists the `layers`.
```sh
aether call entity.patch '{"entity":"/thing","patch":{"Animator":{"events":[{"clip":"Attack","time":0.4,"name":"strike"}]}}}'
aether call animator.play '{"entity":"/thing","clip":"Attack"}'
```
Without an `AudioListener` (an entity of its own that has one) sound is heard on the camera's view axis, as deep as the
character nearest to it, and quieter the further off. No speaker is needed to check sound: `audio.capture` runs the game and writes what is heard to a wav file.
```sh
aether call audio.capture '{"seconds":1,"name":"heard"}'
aether call sim.reset
```
`window.record` films a window with its sound. Too slow? `window.status` with `{"passes":60}` tells what each pass of the GPU takes while
the game runs; `window.set` with `{"max_fps":20}` before it, so that each picture is alone there. Without a window, `capture` has `gpu.passes_ms`.
