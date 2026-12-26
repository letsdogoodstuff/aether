# Nexus: command server, client protocol, CLI and MCP bridge

Implements [command-api.md](command-api.md) on the scene core. Confirmed by the lead on 2026-12-22; defects from an independent review fixed since.

| Target | Contents |
|---|---|
| `aether_protocol` | framing, socket path, blocking client; depends on `core` and `platform` |
| `aether_nexus` | registry, engine (commands, transactions, journal, simulation control), server |
| `aether_mcp` | the stdio MCP bridge; a client of the engine, not part of it |
| `aether` | `run --headless`, `call <command> <json>`, `describe`, `mcp` |
One `CommandSpec` registration (`registry.h`) yields validation, CLI help and MCP-facing JSON Schema.

## Threading

- The thread that calls `Server::run` owns the worlds and runs every command; `Engine::handle` refuses other threads.
  Commands run only between simulation ticks (60 Hz while playing), in slices of about 8 ms. When nothing is due, a
  request wakes the thread and runs at once.
- One I/O thread does all socket work, non-blocking: framing, JSON parsing and serialising, and `cancel`.
- Queued requests are taken round-robin by connection, so one flooding client cannot starve another.
- A command is atomic and is not split across ticks, so a large one delays the tick by its whole duration.

## Protocol

A frame is a 4-byte big-endian length and that many bytes of UTF-8 JSON, over a Unix socket. The path is
`$AETHER_SOCKET`, else `<folder>/<hash of the canonical project path>.sock`, where the folder is `/tmp/aether-<uid>`, on Windows
`%LOCALAPPDATA%\Aether`; mode 0600 (on Windows the rights of the folder), the peer's user checked,
one engine per socket and per project: `run` locks the project directory
itself, so any path or socket to it is refused (exit 3, naming the holder) until the holder exits. `session.open` with `project` is refused by an engine serving another one. The bridge
always sends it; `aether call` does unless given `--socket` without `--project`. A refused `session.open` stops both.

    request  {id, cmd, args, session, txn, dry_run, timeout_ms, request_key}
    success  {id, ok: true, result, affected, affected_total, revision, warnings}
    failure  {id, ok: false, error, revision}

A change carrying a `request_key` already used by its session gets the first answer again (`replayed: true`); the
last 256 are remembered. `affected` lists at most 1,000 IDs. A request of more than 4M JSON values is refused. A
client is disconnected for a frame over 32 MiB, 256 MiB of unread responses, or 30 s stalled; 32 clients, 64 queued.

## Commits, transactions, undo

- Every change (direct command, commit, undo, redo, restore, `sim.keep`) becomes per-entity before/after records
  applied by one `World::apply`. A failed or dry-run batch leaves content and revision alone, but uses up entity IDs.
- A transaction holds two forks of the scene: an untouched base and a private overlay. Commit compares the authored
  world's versions with the base's, per component, parent link and entity, for everything written, including writes
  that changed nothing. Structure is checked by applying the result to a scratch copy.
- **Reads:** commit asks every recorded `scene.query` again, of the current scene and of the base; a different answer
  (count, or any row on the page, which includes path and parent) is a conflict. So are a path used by an operation
  that now means something else, a changed copy source, and a moved `keep: world` anchor. Past 64 distinct queries,
  100,000 paths, or 1,000,000 (changed entity, query) pairs, any doubt is a conflict.
- A conflict reports base, current, proposed and the writing session, and **closes the transaction** (not retryable).
  Stage 5 should let an agent keep it and resolve only what conflicts.
- Undo and redo are new commits, refused if a value they would replace has changed since. Stacks are per session;
  agents sharing one pass `entry`.
- Entity IDs never repeat within a project, across `scene.new`, `scene.load` and restarts (`.aether/state`; after a
  crash they skip ahead by up to 2M). Other sessions get a `scene_replaced` warning when the scene is replaced.
- `scene.save` writes only new files and existing Aether scenes, never under a hidden name; it adds `.scene`. A file
  changed on disk since this engine loaded or saved it is a conflict unless `overwrite: true`.
- Transactions expire after 600 s idle (16 open at most) and roll back when their connection closes. So
  `aether call --txn` cannot span separate invocations.
- Journal: 1,000 entries or 250,000 entity changes, oldest dropped first. Snapshots: 64, copy-on-write.
- `scene.new` makes an empty scene, or with `content` `default` one to start from: `/sun`, `/floor` and `/camera`.
  The floor's tiles send back 0.21 on average, with roughness 0.565, as those of Unreal's Basic level do. `plain` is the same with a floor of one
  grey instead of tiles, albedo 0.18 and roughness 0.8, for measurements.
  `aether run` and an engine that `aether mcp` starts open that one in a project without any scene file and without recovered
  work. `--empty` starts without it.
- `scene.load` and `scene.new` clear journal, undo, snapshots and transactions; with unsaved changes or open
  transactions they require `discard: true`.
- Scopes (`session.open`): `scene.write[:/path/**]`, `project.write`, `sim.control`; default everything.
  Session names attribute changes; they are not a security boundary. Sessions limited to a subtree delete only their
  own snapshots and together hold at most half the transaction and snapshot slots (each 4 transactions, 8 snapshots).

## Recovery after a crash

While the authored scene has unsaved changes, a copy is kept in `<project>/.aether/recovery.scene`: one header line
(revision, time, scene path, entity count, length, checksum), then a scene document as `scene.save` writes it. A writer thread builds it from an
immutable `Snapshot` and replaces it atomically; it is removed once the scene is saved, discarded, or the engine exits
cleanly with nothing unsaved. The user's scene files are never written except by `scene.save`. Before a save,
`scene.new` or `scene.load`, `.aether/state` records what it supersedes, so a kill never brings older work back.
Symbolic links in `.aether` are not followed: recovery is off and says why.

- **What a kill can lose:** the changes of the last `max(delay, write) + write`, where `write` is the time to write
  one copy and `delay` is 1 s, shrinking to 0.1 s as writes slow down. That is at most 2 s while a write takes under
  0.9 s, and two writes plus 0.1 s beyond that (an unoptimised build takes 1.3 s per 100,000 entities). A command
  that blocks the world thread adds its own duration.
- On start the file is loaded as the authored world, marked unsaved. One that cannot be read is renamed to
  `recovery.unreadable-<time>.scene` and the scene starts empty. `recovery.discard` or `run --discard-recovery`
  throws recovered work away.
- An engine refused the project (possible only when embedded) keeps no recovery file and cannot save. An unwritable
  project is reported and the engine carries on. `recovery_problem` is sent once per session per new failure spell.
- Each session gets `engine_restarted` once in `warnings` (after a crash, a restored file, or when its client saw
  another instance): what was recovered and its age, and that history, snapshots, transactions and simulation are
  gone. The bridge repeats it in words. `status.recovery` shows the state.

## Simulation

`sim.play` forks the authored world; `pause`, `step N` and `reset` act on the fork. Edits during play apply to the
authored world and are forwarded to the fork, except components the simulation has written. `sim.keep` commits chosen
simulated values back. A `SimSystem` hears `reset()` when the running world is new or gone.

`game.restart` (tools and scripts) goes back to the first tick, playing or paused as before: the running world is forked
from the authored one as it is now, chance has the same seeds, and scripts run the code that was compiled, so the same
inputs give the same run. From a script it happens when the tick is over. Inputs queued by `sim.input` are dropped and the
record begins anew; a key still held is not "pressed" again.

`game.load_level {path, carried?}` (tools and scripts) puts the run into another scene of the project. From a script it
happens at the end of the tick, in the one place where `game.load` and `game.restart` happen; the one asked for last wins.
The run then is a fork of that scene: the clock, the input and its record go on, everything else begins as in a new run.
`sim.keep` is refused there and edits of the authored scene are not forwarded. Saved games hold the scene's path and the
carried value (up to 64 KB of JSON); a save without them is of the authored scene. Recovery keeps the authored scene
alone, never a run, in a level or not. `sim.reset` and `game.restart` return to the authored scene. `audio.play {keep: true}` (only without a place) goes on through a change of level
and is not started a second time while it plays; all other sounds stop.

**No tick runs without the files that it reads**, or how long a disk takes would decide what happens in the game, and a recording, a
saved game or a test would go another way on another computer. These are the models with a mesh below an `Animator` (its joints,
which clips move and sockets sit on), the clips, and the meshes of colliders of the shape `mesh`, over which paths are found
too. It holds wherever a run comes to need them:

- before the first tick: `sim.play`, `sim.step`, `game.restart`, a change of level; and `game.load`, before anything is put back.
  A playing run is held by `advance()`: a window keeps its last picture and can say that it waits, commands are answered. Stepped or
  paused, and in `game.load`, the call waits instead; the window goes on by itself.
- when a script, the game's C++ or an edit from outside gives an entity such a file during the run. A script's call waits within
  its tick, so that what it asks next already sees the mesh. Waiting takes none of a script's time or steps, nor of the second that
  each of its commands has. What it works out itself counts as ever, and at a table it is the player's share who caused it.
- when a script or the game's C++ asks for what only the file knows: `bounds` in `scene.query`, a material in `mesh.set`, a clip in
  `animator.play`, a model in `assets.instantiate`.

What is only drawn (all other models, textures) holds no tick up: the picture has it when it has come. A file that is missing or
broken holds nothing up either. A wait ends when no file has come for 60 s (`EngineOptions::asset_wait`): a slow disk that goes on
delivering is waited for, and however many files a tick asks for in vain, it stands still for that long once. Then the run goes on
without them, the log says so, and `sim.recording` lists each under `without` with the first tick and the reason, and once more
with `came` if it is read after all, because from there on the run is another one. `EngineOptions::slower_assets` makes every
import take longer, for tests (`nexus_waiting_tests`).

**A window waits for the whole picture of a new level.** After `game.load_level` and `game.load` a window (or a recording of it) keeps
its last picture, and after half a second its loading picture, until every model and texture that the new scene names is there. The clock
of a playing run stands so long, so that nobody is beaten behind a loading picture. The ticks are the same as without a window, they only
come later: the wait is in no hash, save or record. It goes only for the files that the new scene brought along; what is imported or
placed in the run never holds the clock. At a table (`net`) the loading picture shows and the clock goes on, because one slow disk would
stop everybody. Without a window nothing waits for a picture. When no file has come for 60 s (`asset_wait` again) it goes on, with one line in the
log that names the files. Commands are answered in every wait of a playing run, and `status` says under `simulation.loading` how many files are
left, which, whether the simulation or the picture needs them, whether the clock stands, and for how long at most if no more come.

**For the picture a new level is another world**: its light and exposure start anew and its first picture has every mesh. That holds
for `game.load_level`, for `game.load` of a save made in another scene, and for `game.restart` out of a level. Within one scene
`game.load` and `game.restart` keep the light. Known: the renderer drops the meshes that no picture shows, so a quick load that brings
back many models which were removed since may show them over a few pictures.

`sim.step` takes `actions` (held for its ticks, as in `sim.input`) and returns `log`, the first 50 lines those ticks
logged, `log_left_out`, and `broke`, the scripts switched off in them. A script that does not run (no file, a type error, a
parameter it does not declare, an error while running) is a warning of every `sim.step`; the commit that puts it on an entity
(`entity.create`, `entity.set`, `entity.patch`, `scene.apply`, a transaction) is answered once the compiler has checked it, with a
warning naming file, line, what is wrong and what to do; after 2 s it is answered anyway, with "still checking". `script.status` lists every entity with a `Script`.

`sim.step` can report from every tick: `watch` lists `{entity, component, field?}` and `samples` gives the values in that
order (null where there is none then; ticks times watched at most 10,000 and 4 MB), and `times` gives what each tick took,
in all and by system (at most 3600 ticks). Times are of the clock and differ from run to run.

Physics (`physics`, Jolt) is such a system. An entity with `Collider` is solid; `RigidBody` lets it move (kinematic: it
follows its `Transform` and pushes), and the colliders below it are parts of its shape; `CharacterController` is an
upright capsule that walks. Sensors, and what hangs under a character, are bodies of their own that go along. Every tick
compares the running world with what physics saw, so edits and script writes need no other call, and writes back the
`Transform` of what moved; those count as driven. A dynamic body is teleported only when its own `Transform` is changed, not
when a parent moves. Layers: `layer` and `mask` on `Collider` and `CharacterController`; `<project>/physics.json`
(`{"layers": [...]}`) fixes the names, else any name is one. `sim.raycast` (with `layers`), `sim.contacts` (touching now,
and what began or ended in the last tick), `sim.motion` and `sim.sees` ask; `sim.impulse`, `sim.velocity`, `sim.place` (also a
character) and `sim.move` (walking velocity until told otherwise, one jump) tell. All need a run; asking changes nothing
that the next tick does. `sim.sees` tells whether the way from a place or entity to another is free: it sweeps a sphere
(5 cm by default), which a slit narrower than it stops, where a ray slips through; `eye_height` moves ends that are characters from their middle to that height above the feet. Contacts are asked of the shapes, within 2 cm, so sleeping bodies still touch. Between ticks a
window draws what moved part of the way (`render::between`), one tick behind; jumps over 10 m are not drawn on the way.

Animation (`animation`, ozz) is such a system. Systems run in this order: scripts, animation, physics, so that a script's
choice of clip shows in the same tick and physics has the last word on places. `assets.instantiate` puts an `Animator` on
the root of a model that has clips. Its `clip` names one, also of another file whose joints have the same names; another
name goes over from what is shown within `blend_time`. Any change of `restart` plays the clip again from `time`, the same
way; the number itself means nothing, so saving and loading does not start anything. `animator.play` (`clip` by name,
`blend`, `loop`, `speed`, `time`) sets the clip and counts. A model without a skin plays too: its moving nodes carry a
`Socket`. A `Socket` sets the `Transform` of its entity to where a joint is, so that swords and hats, lights and colliders
go with it. How far clips are is state of the run: `sim.animation` tells it, `sim.reset` starts over, and the same ticks
give the same poses. In the authored world `Animator.time` says what is shown. `Animator.events` lists
`{clip, time, name}` (64 at most; `clip` by name or reference, `time` in seconds of the clip): the script of that entity hears
`on_message(name, null, entity)` once each time playback passes it, in the same tick, also over several rounds in one tick (18
at most), backwards, and when a clip begins at that second. Only the clip that `Animator.clip` names fires, not one being
blended out. Playback time is all the state there is, so a saved game needs nothing for it. Meshes with a skin write nothing back into
the world: `Extractor` asks the `Player` for their joints.

`Animator.layers` moves a part of the body over the clip: up to four slots, applied in ascending order, each
`{clip, from, weight, speed, loop, time, blend_in, blend_out, restart, additive, reference: {clip, time}}`, `{}` when empty.
`from` names a joint: it and all below it (a hard edge); without one, all. A slot's clip fades in over `blend_in`, changes over
to another within it, and with `loop` false fades out over its last `blend_out` seconds; an empty `clip` fades it out. With
`additive` the slot adds what its clip does beyond the pose of the `reference` clip at `reference.time` (ozz additive layers),
which is named and never guessed. `animator.play` writes a slot when `layer` (0 to 3) is given. `sim.animation` lists them under
`layers`: one that never had a clip is not there, one that has ended says `ended` with weight 0. Events fire for a slot's current
clip too. A joint that `from` names and the figure lacks moves nothing, and is logged. How far the slots are is saved with a game.
Nothing of an Animator goes to other players by itself: a game with several sends what they are to see (the clip, the layers and
when each was started) with `net.send`, and each machine writes it to its own figures.

A game script is TypeScript, named by the `Script` component (`file`, `params`); `docs/scripting/door.ts` is the example and
`docs/scripting/aether.d.ts`, generated from the schemas of the components and commands (`script.types`), is what it is checked
against. `script.check` reports type and parameter errors with file, line and column without running anything. The TypeScript
compiler is a development tool (`engine/script/toolchain.h`, its own thread and engine, 20 s and 512 MB for a check); what runs
is the same text with the types stripped, lines and columns kept. TypeScript's own library belongs to the engine: a project
cannot replace it through `node_modules`. What it answered is kept, errors too, while the
declarations and every file it asked for read the same, so `sim.reset` compiles nothing anew; opening a scene starts the
compiling of its scripts beside everything else, and the first tick waits only for what is left. A compiler not yet running
waits a quarter of a second for that, so that a short visit does not pay for it, and closing ends a check under way. A script reaches the scene through handles (`find`,
`entity.transform.position = ...`, `entity.animator.play("Attack")`) and through the listed commands (`aether.call`), and
nothing else: no files, no network. Each script file has a JavaScript heap of its own (16 MB, or `memory_mb` in its `script({ ... })`: at most
256 for one file and 768 for all the files together that ask for more than 16; its top level still runs under 16, and
`script.status` says what each file uses), shared by the entities that run
it, with the built-in objects frozen; limits count work, not time, and a script that throws or overruns is switched off for its
entity, with file, line and entity, while the run goes on. What counting does not see is one long call of a built-in function: a
quarter of a second of processor time ends that, also in the middle of a sort, a search or `JSON.stringify` (our patch of QuickJS
asks inside those loops; `tests/script/loops_test.cpp` holds what was found to run on for seconds). A run repeats: `Math.random` has a seed of the run and `Date` tells
the time of the simulation. A saved file is compiled again and swapped in, `state` kept where its shape allows (a variable
outside `state` begins anew); a file with errors never replaces the running one. The binding (`engine/script/runtime.h`,
`Host`) knows nothing of the scene's types beyond fields, so another language can sit on it.

Scripts by others than the game's makers (a player's, or what an AI writes while people play) are not among these: `author.*`,
`engine/nexus/src/commands_author.cpp`, described in `docs/scripting/authors.md` with what it does not protect from. They have a
system of their own after the game's scripts, a heap and a budget for each author, and see one entity and what is below it. What
the clock decides about them is in `sim.recording`, as are their sources, so that a run with them repeats. A script of the game's
own that calls itself to the end of the stack and goes on from there finds that end at the same depth in every run of one build, but not on another computer.

Scripts tell each other things with `entity.send(name, data?)` and `scene.send(name, data?)` (every script, the sender's
too), heard by `on_message(name, data, from)`. Delivery is in the same tick, after all updates, in the order of sending;
what a receiver sends is delivered next, at most 8 rounds, then an error names the sender and the rest is dropped. So
nothing waits between ticks, and saves and recordings need nothing for it. `data` is a copy through JSON, at most 4 KB (an
entity arrives as its ID); a name has 64 bytes at most; a tick takes 1000 messages; delivery may do as much work again as
the tick's updates, and what is over that is dropped with an error. Sending to an entity that has gone returns false.

Input (`input`) is the first system of a tick: one value per action for everything that runs in it. `<project>/input.json`
names the actions of the first player (defaults: move, look, jump, attack, interact, run); keys are named by their place on
the keyboard (SDL scancode names), so WASD lies the same on a French or German one. The window reports devices to
`engine/input` only while a run plays; the simulation never sees a key. `sim.input` sets actions for ticks of a run without
a window, and `sim.recording` returns what every tick saw, in the form `sim.input` takes back: the same inputs, the same
run. Scripts read `this.input`; `docs/scripting/walk.ts` and `follow_camera.ts` are a third person game in two files.

**The pointer.** A run begins with the mouse held: it turns (`look`) and has no place. `game.cursor {free: true}`, which a
script may call, lets it go: the window then shows the cursor, and `this.input.pointer` has its place in the picture (0 to 1
from the top left, with the aspect), its buttons, the wheel's notches of the tick, `over_ui` (a screen of `ui()` is under
it, a menu is open, or a button went down there; scripts without `always` do not see such a button) and `ray`, from the
camera through it, as `sim.raycast` takes it. Without a window `sim.input`'s `pointer` is it, `sim.recording` returns it
and saved games keep it. It does not press the buttons of screens without a window: `ui.press` does that.
`docs/scripting/orbit.ts` orbits, zooms towards the pointer and picks.

**Documents.** A game's own files (campaigns, a library) are not saved games: `document.list`, `document.read` and
`document.write` keep text of up to 4 MB under a name in `saves/documents/` (an exported game: its user data folder), at
most 1000 and 256 MB. A name is up to four parts of a-z, 0-9, `_`, `-` and `.`, so that it is the same file on macOS and
Windows; scripts never see a path. A write replaces the file whole or not at all, and the version it replaces is kept in
`saves/documents-before/` (`previous: true`). `document.remove` takes a document away and keeps its last text there, so
`document.list {removed: true}` names it and reading with `previous` and writing brings it back; removed ones count
against the same limits and the oldest go first. What a script reads is not in `sim.recording`. Import and export through a
file dialog are not there yet: they would copy between a chosen file and a document.

**Meshes made while the game runs.** `mesh.set` takes positions, indices and optionally normals, UVs, vertex colours and
material groups (a script may give the number lists as typed arrays, which are then taken as they are), and `runtime:<name>` then stands wherever a mesh does (`MeshRenderer.mesh`, a mesh collider). Setting a
name again replaces the mesh: the rasteriser, the ray scene (and so shadows, bounced light and reflections) and the
bodies take the new one at once, what rested on it wakes, and only that mesh is built again. So terrain that is edited
live is made in pieces, a mesh each. The meshes belong to the run: `sim.reset`, `game.restart`, `game.load` and a change of
level drop them, and they are not in saved games; a script makes them from its own data (`mesh.list` says which are
there). Limits: 262,144 vertices and 1,572,864 indices a mesh, 1024 meshes and 4,000,000 vertices a run.

What a saved game does have are the triangles that its colliders take from such meshes, because the bodies are put back before
the game is asked for anything. So after `game.load` the ground is solid at once, with the triangles it had, and undrawn
until the game makes the mesh again. If it makes the same triangles, nothing about the bodies changes; if others, they take
those; `mesh.remove` takes them away. A save without them (made before 2026-12-25), or with damaged ones, is loaded with a
warning that names each mesh: the bodies keep their places and velocities, contacts are found anew, and whoever is under way by
`nav.go` sets off again. A refused `game.load` leaves the run as it was, with all its meshes. A vertex takes 16 bytes of the
file, and a triangle 16.

What a piece of 64 x 64 cells costs (measured 2026-12-24 on the M4: 4225 vertices, 8192 triangles with normals, UVs and
colours; Mossbell Brook in radiance mode at 1920 x 1080 native, live pictures without a window, one piece replaced in each
of 120 ticks; one run, medians):

| ms | no change | plain arrays | typed arrays |
|---|---|---|---|
| the tick with the script's `mesh.set` | 0.04 to 0.06 | 4.87 | 0.30 |
| the picture that first has it (upload, BLAS, CPU and GPU) | 20.8 to 21.7 | 22.1 | 21.3 |
| GPU time of that picture | 19.7 to 19.8 | 20.7 | 19.9 |
| longest tick and picture | 25.8 to 27.0 | 30.8 | 27.4 |

The new triangles are on the GPU in that same picture, and what they add to it is within the noise. Terrain that is
edited live gives typed arrays.

Audio ([audio.md](audio.md)) is the last system: it hears where the others have put things. Without an `AudioListener`
the ears keep the camera's direction and stand on its view axis as deep as the `CharacterController` nearest to that axis
(none in front, or one within 1.5 m: at the camera), going over to another one in half a second.

### Saved games

`game.save {slot}` writes the running world, between two ticks, to `<project>/saves/<slot>.save`: the scene's entities as far
as they differ from the loaded scene, each with all its fields, the tick, each script's `this.state` and each file's random numbers, the bodies (with
Jolt's own record), clip times and the last tick's input. `game.load {slot}` puts it in place of the run; on any failure what
ran goes on. A script may call `game.save`; it happens when the tick is over. **The same inputs after a load make the same
run**, tick for tick (`sim.hash` gives a fingerprint per part; tested). That is so on one system with one build, not yet
between macOS and Windows: there, physics and scripts part in their last digits.

- `this.state` may hold what JSON holds, plus `Set`, `Map`, `Date`, typed arrays, `NaN`, infinities and entities; anything
  else makes `game.save` fail, naming the entity and field. Module-level `let` and `var` and waiting promises are **not**
  saved; `script.check` warns of module-level variables that a function assigns.
- The first line of the file holds its format, the length and a hash (FNV-1a) of the rest, which is JSON. A file that does
  not fit them is refused unread. The hash finds damage, not intent, and saves are passed between players: Jolt's reader
  trusts what it reads, so its record is walked first and handed to it only if it is about exactly the bodies just made
  (ids, order, counts), every number is finite and bounded and it ends where it should (`engine/physics/src/record.cpp`,
  which follows the pinned Jolt field for field). Fuzzed under the sanitizers (`nexus_save_tests`).
- Scene file changed since the save: applied by entity id, with warnings; an entity that is now another kind of thing (other
  name and no component but Name and Transform in common) is left as the file has it. Bodies then keep places and
  velocities, and contacts are found anew.
- Navigation is held whole: who is on the way where, their paths, the avoidance state, what the run has seen move, and the
  meshes as the pieces they were built from (a build under way included). The same ticks follow a load, tested. In another
  scene or build those under way are only sent off again to the same goals.
- Sound is held as bookkeeping: what plays, on whom or where, its pitch and volume, and its place in the clip to the
  sample. A device starts it again from there with the 5 ms ramp, so what is heard in the first ticks after a load is not
  sample for sample what was heard the first time; game state does not depend on it.

### Players' files

A player hands the running game a model (`.glb`, self-contained `.gltf`, `.stl`) or an image (`.png`, `.jpg`):
`game.pick {kind}`, then `game.picked {pick}` until it is `ready`, `failed` or `cancelled`. Scripts see neither a path nor
a byte; they get `user:<32 hex of the content>.glb|png|jpg|stl`, which works wherever an asset is named (with
`#mesh/...` and the like for a model's parts, and as the `src` of `ui.image`). `game.assets` lists what is kept,
`game.forget` removes one, and what still names it shows nothing. The same file is the same name, so it holds in saved
games, documents and at the next start.

- The files lie in `<data>/saves/.files`, each with what it is beside it (`<name>.json`, written once the import is in)
  Their cooked forms lie outside `saves`, in `<data>/.aether/files_cache`: what is there is believed, so it is not handed
  on with a saved game. In a shipped game `<data>` is the player's folder; its own assets stay as exported.
- **Without a dialog**, `game.choose {pick, path | cancel}` answers (a tool with `asset.write`, with a file inside the
  project, as `assets.import` has it; scripts cannot call it),
  and `--pick FILE`, for `aether run` and for an export's check run (`--ticks`), answers the picks in order. In a check
  run, ticks wait while a file is read.
- **The dialog** is the system's (SDL), over the window of `aether run` and of an exported game, offering only the kinds
  that can be used. It lets the mouse go first; the game runs on behind it. A check run opens none. Without a window and
  without `--pick` a pick stays `choosing`. On macOS it is **untried by a person**; on Windows it is written and **never run**.
- **Limits**: 512 MiB a file, 4,000,000 triangles, 1024 files and 4 GiB together; the cooked forms are kept
  below another 4 GiB (the oldest go first and are made again when needed). Images above 4096 pixels are reduced;
  `notes` says so, as it says what else was left out, and from 1,000,000 triangles on that the game may slow down.
  `.fbx`, `.gif` and `.webp` are answered with "this kind can't be used yet".
- **As a collider** a mesh may have 1,050,000 triangles at rest and 300,000 if it moves (any mesh, not only a picked one):
  the shape is built on the game thread, 0.47 s and 2.2 s for 1,000,000 on an M4. Above that the collider is a problem that says so.
- **STL** names no unit (`unit: "none"`, the numbers as written; the game scales). It is Z-up by custom and is turned
  to Y-up. Triangles are wound to agree with the facet normals the file states.
- **Untrusted**: a glTF file that refers to another file is refused, so is what is none of the kinds by its content or
  name; errors hold no paths. A small file that asks for much is refused before it is unpacked, a link in the folder is
  not followed (read or written), and what a killed run left half done goes after an hour. An import ends when it is
  cancelled (by `game.forget` or by quitting), after 300 s of processor time (players' files only), a JPEG with more than
  100 scans (or 16 over 16384 x 16384) is refused, or when its pictures unpack to more than
  8 GiB over all; single steps inside it (simplifying one large mesh, say) are finished first.
  `nexus_pick_tests` mutates files (`AETHER_FUZZ_SECONDS` for longer).

## Terrain

`engine/terrain` is plain C++ with no knowledge of the engine: a `Field` takes strokes and answers questions over spans
of points (`heights_below`, `solid`, `materials_at`, `rays`); every `const` member is safe from several threads while
nothing changes it. The `Terrain` component holds bounds, cell size, materials and the list of strokes (`add`,
`subtract`, `smooth`, `paint`, `flatten`, `erase`; `ground`, `box`, `sphere`, `hill`, `path`, `prism`, `trench`). The
strokes are what is saved, journalled and recorded; samples, meshes and colliders are a cache that any machine builds
from them. `commands_terrain.cpp` connects it: `terrain.add`, `terrain.remove`, `terrain.query`, `terrain.status`.
Scripts and games change the running world, everything else the authored one, with undo.

The surface is surface nets (S. Gibson, "Constrained Elastic Surface Nets", MICCAI 1998; MERL TR99-24) in pieces of 32
cells a side; a piece owns the edges whose lower end is in it, so neighbours share their border vertices and normals. A
changed stroke builds again only the pieces it reaches. Materials are blended per vertex into vertex colours; there is no
terrain shader, textures or detail yet.

A stroke's `rough` is metres of noise on its surface, in three octaves whose lattices are 1.82, 0.90 and 0.45 m wide.
Bumps narrower than about two cells cannot be meshed (they come out as single folded triangles, dark in sunlight), so
the two finer octaves are only there when the cells carry them: an octave fades out as its lattice goes from three cells
wide to two. The second is whole up to cells of 0.30 m and gone from 0.45 m; the third never shows, as cells are 0.25 m
or more; the widest is always there. Whoever wants finer rock takes smaller cells. (Terrain saved before this looks
smoother than it did where its cells are larger than that; its strokes are unchanged.)

**When a change shows.** Loading a scene and editing the authored world build at once. In a run the pieces are built on
worker threads and taken at the start of a later tick, the same one on every machine: 3 ticks after the change for up to
200,000 samples, one more for each further 200,000, at most 600. Drawing, rays, physics and queries change together at
that tick; a worker that is late holds the tick. Navigation reads the new colliders then and follows with its own 6
ticks. A game saved in between keeps what is shown and what is due.

A terrain collides as one static body of one mesh per piece (`collide`, `layer`), has no scale or rotation (only its
entity's position moves it), and a rigid body or `Collider` on the same entity is not added to it.

## Navigation

`engine/navigation` (Recast and Detour; `commands_nav.cpp` connects it). Any CharacterController walks: `nav.go`
`nav.stop` `nav.state` in a run, `nav.path` in a run or on the authored scene; scripts get `on_arrive` and `on_no_path`
the tick after. There is no component and no setting. The system runs after scripts and before animation and physics,
and moves characters as `sim.move` does.
It also turns them: the walker's +z (where glTF figures face) to where it is steered, about the vertical, at `turn` degrees
a second of `nav.go` (default 540; 0 leaves the rotation alone, for a script that turns it). This is a part of the walk, not
a setting of the component, because nothing tells whether a script means to turn a walker; a walker that slides sideways
or backwards is the worse default. It overrules a script's rotation while the walker moves at 0.2 m/s or more. A later `sim.move` of the entity with a horizontal velocity takes it back from
navigation; one without (an idle script, or only a jump) does not.

- **Ground** is what physics has as solid, not what is drawn: static colliders, kinematic ones that have not moved for
  15 ticks, dynamic ones that have not for 60 and are higher than a step. Sensors and characters are left out. So a door
  needs nothing: its collider is gone from the mesh while it swings and built in where it comes to rest.
- **One mesh for each size** of character (radius, height, step, slope, collision mask; radius and height rounded up
  and step and slope down to 0.05), at most four in a run. Cells are a third of the radius, tiles 48 cells.
- **A change** rebuilds the tiles that it touches, on three worker threads, and shows 6 ticks after it was seen. The
  first mesh of a size is waited for in the tick that needs it, and so is a build that is late: a run is the same every
  time. `nav.path` and `nav.state` change nothing in it.
- **Others**: characters steer around each other (Detour's obstacle avoidance, all sizes and the player together). Two
  that want opposite ways where there is no room for both: one steps aside or backs out, and waits, and so do those
  behind it. Through a 0.96 m doorway four from each side get past each other; **ten from each side jam there**, and
  most of them end with `stuck`. Waiting in a queue that moves does not count as no progress, for at most 20 s.
- **Follow** (`follow`): a new path at most every 10 ticks for each follower, spread over the ticks, and only once the
  target is 0.5 m from where the last path led. One path is one search: 0.8 µs on a mesh of 12 × 8 m, so at the worst
  (every follower, every 10 ticks) it does not show; it grows with the ground that the search has to cross.
- **Not getting there**: it walks as near as it can, then `no_path` with `reason`, `nearest` and at most three entities
  in `blocked_by` (a closed door is named first). No progress for 2 s: a fresh path, and after 2 s more `no_path`,
  reason `stuck`. It tries again when the mesh changes or a followed target moves, not merely because whoever stood in
  the way has left.
- **Measured** (M4, release, 2026-12-23): in the converted Ekadia vault (57 solid colliders, 684 triangles, 8 tiles)
  the mesh of one size is built in 1.2 ms, and a tick of navigation with 15 to 20 walkers under way takes 0.08 ms at
  the median, 0.19 ms at the 99th percentile, 0.25 ms at most.
- Not there: jumps, drops higher than a step, ladders, moving platforms, areas with a cost, a picture of the mesh.

## Text and menus

- **Form.** A script's `ui()` returns a tree of `ui.box/text/image/button/slider/toggle/list/field` with a part of CSS flexbox
  as `style`. It runs after the updates of every tick and only reads: the game is closed to it and the random numbers it
  takes are given back. It must not change `this.state`; that is not checked. State stays in `this.state`; the tree is
  never saved, and is drawn again as a saved game loads.
- **Cost.** A tree equal to the last one is not parsed or laid out again, and its version stays. Layout and text
  measuring happen only when someone asks (`ui.tree`) and when a changed screen is drawn. Not timed yet.
- **Drawing.** `ui::Painter` makes an `Overlay` for one size: rectangles and glyphs in pixels, and an atlas of glyph
  coverage (FreeType, unhinted, at the size drawn). The renderer draws it over `final` after upscaling and tone mapping,
  in both modes, blended on the displayed values as a browser does. `hdr` and the other buffers never have it.
  Captures and videos have it in the running world unless `ui` is false. `docs/scripting/hud.ts` is a whole HUD.
- **`ui.tree`** gives every element with kind, name, text and box, in units of 1/1080 of the picture's height. It works
  without a GPU.
- **Limits** (a project's trees and fonts are untrusted): 2,000 elements, 32 deep, 4 KB of text each and 64 KB in all;
  font files 32 MB, 65,535 glyphs, outlines only, at most 16 named at once.
- **Menus.** A screen with something to press is a menu, unless its root says `modal: false` (a HUD with a button); a
  screen with a `modal: true` box is one too, and focus and pointer stay in that box. While a menu is open the window
  lets go of the mouse and scripts without `always: true` see no keys, buttons or axes; what is down as it closes stays
  unseen until let go, so the click that closes a menu does not also swing. This holds too when the button loads a
  saved game: what was down on the menu stays unseen in the loaded one.
- **Focus and events.** Buttons, sliders and toggles that have a name (a button: or words) share one focus between
  arrows, Tab, the gamepad's cross and left stick, and the mouse; Return or `a` press, Escape or `b` are "back". A menu
  opened by key or pad gives its first element the focus; with the mouse nothing has it until the pointer is on it. The
  focus belongs to the player, not to the game. What comes of it are events (`click`, `change`, `back`), delivered to
  `on_ui` of the script whose screen it is and kept in `sim.recording`. Without a window, `ui.tree` says what is
  `pressable` and `focused`, and `ui.press` presses by name; two of one name are reported, and neither is pressed.
- **Fields.** `ui.field` is a line to type into (`multiline`: lines; Shift+Enter makes a new one, Enter submits). Its text
  is the script's `value`: typing sends `change` with the whole new text, and nothing shows that the script does not
  keep. `max_length` counts characters (1000 unless said, 4096 bytes at most). A field has the keyboard after a click,
  Tab, `autofocus` in a menu or `ui.focus`; while it does, the game gets no actions (keys held then stay unseen until let
  go), Escape and a click elsewhere only take the keyboard back, and Tab goes on to the next element. Cursor, selection,
  clipboard (copy, cut, paste; of a secret nothing) and input methods are the player's. `ui.type` does the same without a
  window (`text`, `keys`, `submit`), and `ui.tree` shows `value`, `typing`, `cursor` and `selection` in characters.
- **What is recorded.** `sim.recording` holds what players type, as `change` and `submit`. A field with `secret: true`
  (room codes, passwords) is different: the engine keeps its text and `value` is not looked at; it shows dots, can be
  pasted into and not copied out of, is without `value` in `ui.tree`, is not in saved games, status or logs, and is
  recorded as dots, so a replay types dots. The script gets the text in `change` and `submit`; what it keeps in
  `this.state` is in saved games, so it should not keep that there.
- **Scrolling.** `overflow: "scroll"` on an element with a name: what is in it keeps its height and can be turned with the
  wheel, dragged by the bar at its right edge, or is brought into view when keys come to it. `stick: "end"` keeps it at
  the newest while it is there. Vertical only. Where it is scrolled to is the player's, not the game's: not saved, not
  recorded. `ui.scroll` does it without a window; `ui.tree` gives `scroll` and `content`.
  Every line of a list is made and laid out, seen or not, so give it the last 200 at most. Measured 2026-12-24 on the M4
  (release, headless, one run, a list of chat lines that does not change): a tick 0.25 ms with 200 lines, 0.6 with 500,
  1.2 with 1000; laying it out, which a new line, a moving pointer over a menu and `ui.tree` do, 0.4, 1.0 and 2.1 ms.
- **Dragging.** `drag: true` on a named element: a press that goes more than 6 units is a drag (`on_ui` hears `drag` with
  `start`, `move`, `end`), a shorter one a click. The engine moves nothing: the script does, from its state, so places are
  saved with it. `over` is the named `drop: true` element under the pointer, `over_ui` whether anything drawn of a screen
  is (not the dragged one), and `input.pointer.ray` is there meanwhile, so a figure can be shown on the table and put down
  at `end`. If the element goes or the window loses the input, `end` has `cancelled`. `ui.drag` does it without a window.
  `hovers: true` gets `hover` start and end.
- **Looks.** A button is at least 240 wide and a field 320, unless its style says `width` or `minWidth`. A `width` is taken as
  it is, also a smaller one; up to version fourteen such a button came out 240 wide and such a field 320, and `minWidth: 0`
  had to be written beside it. (`docs/scripting/menu.ts` and `samples/table` give wider ones and look as before; a new project
  has no menu.) A button has 16 of padding and a field 8, unless the style has one. A `modal` box is a dimmed column in the
  middle, and a root that is only a button lies in the middle. Focus draws a ring, the pointer lightens the ground and a
  press darkens it; `focus`, `hover` and `active` of an element say otherwise (colours, border, opacity).
- **Pictures.** `ui.image` shows a PNG or JPEG of the project (32 MB and 4096 pixels a side at most, 64 at once), read
  once a run; `fit` is contain (the default), cover or stretch, and without `width` and `height` it has its own size.
  One drawn under half its size is halved first.
- **Pause.** `game.pause` stops physics, navigation, animation and scripts from the next tick, except scripts with
  `always: true`. Ticks of the run are still counted (inputs are recorded by them), but the game's clock stands: what
  scripts read as the time (`Date.now()`), and specks, water, clouds and flicker. An `always` script that wants time
  while paused counts its own updates. Sounds stand still too, except those with `while_paused`, which is what a sound
  played by an `always` script has. `docs/scripting/menu.ts` is a whole menu. `game.load` asked by a script happens when
  the tick is over; the record of inputs begins anew with it (as with `game.restart`), so a run that used them does not
  repeat from its start.
- **Not yet:** themes, fallback fonts of a project (the engine's Noto Sans has Latin, Greek and Cyrillic), right-to-left
  text.

## MCP bridge

Targets revision 2026-07-28 of the specification (https://modelcontextprotocol.io/specification/2026-07-28): stateless
requests with `_meta`, `server/discover`, newline-delimited stdio. Older clients get the `initialize` handshake.
Tools: `aether_status`, `aether_describe`, `aether_query`, `aether_apply`, `aether_txn`, `aether_sim`,
`aether_command`. Tools for features that do not exist are not listed.

The bridge starts the engine when none answers (log in `<socket>.log`); the engine outlives it. If the connection is
lost mid-request, queries are retried. A change is not: the error is not retryable, says it may have been applied, and
gives the `request_key` to repeat it under. Writes to a stalled engine time out too. JSON-RPC batches are accepted for
2025-03-26. A parse error omits `id` from 2025-11-25 on; older schemas require one, so those clients get `""`.

## Measured

Release build, Apple M4, macOS 26.6.1, Apple clang 21, 2026-12-22, other agents building (load average 4–7):
`tools/heavy.sh build/release/tests/nexus_bench`. One run; round trips are over the socket, simulation stopped.

| Operation | Time |
|---|---|
| `status` round trip, small scene | median 0.022 ms, p99 0.041 ms |
| `entity.create` round trip, small scene | median 0.016 ms, p99 0.022 ms |
| `scene.apply`, 100,000 creates (10.9 MiB request) | 257 ms |
| `scene.apply`, 100,000 patches / `txn.undo` of them | 260 / 267 ms |
| `entity.patch` round trip, 101k entities | median 0.017 ms, p99 0.024 ms |
| `txn.begin`, 101k entities | 18.0 ms |
| `txn.commit`, 100k, nothing else changed | 2.7 ms (2.9 before reads were checked) |
| `txn.commit`, 100k, others changed 1–10 entities, 1–64 queries | 5.4–5.8 ms (2.6–2.7 before) |
| `txn.commit`, 100k, a parent of all renamed | 18 ms |
| recovery snapshot on the world thread, 100k entities | 1.5–1.7 ms |
| recovery write on its own thread (26 MiB) | 124 ms (70 ms on a quieter machine) |
| edit round trip for 6 s, recovery off / on | p99 0.146 / 0.158 ms, max 0.98 / 1.77 ms |
| restore at start, 100k entities | 203 ms |

Scripts, Release build, Mac mini M4, 2026-12-25, nothing beside it. The game's own: the fewest ms of 7 runs with 400 scripts, before and
since scripts by others came in: they are about 3 % slower than in version thirteen, 0.03 ms a tick for 400 `update()`. By others: 64
authors, the median of each of three runs, and the worst of all.

| Operation | Time |
|---|---|
| 8,000 `update()` of the game's own scripts | 20.31 ms before, 20.93 ms now (+3.1 %) |
| 8,000 messages to them | 1.65 ms before, 1.70 ms now (+3.5 %) |
| 8,000 `ui()` of them | 8.83 ms before, 9.07 ms now (+2.8 %) |
| reading the states of 400 of them for a saved game | 27.34 ms before, 12.65 ms now (−53.7 %) |
| a snapshot of the guard stops the game, authors with small states | 0.4–0.8 ms, worst 1.1 ms |
| the same, authors who keep the most they may | 1.9–2.2 ms, worst 9.3 ms |
| `game.save` stops the game, authors with small states | 1.4–2.5 ms, worst 4.6 ms |
| the same, authors who keep the most they may | 347–351 ms, worst 398 ms |

## Tests

`ctest -R 'nexus|player'`; `review_test.cpp` holds one test per review defect, `mcp_room_transcript.jsonl` a recorded
bridge session. Fuzzing: `AETHER_FUZZ_SEED`, `AETHER_FUZZ_ITERATIONS`. No leak checking (no LeakSanitizer here).

## Known limits

- Journal and snapshots are in memory only. Recovery covers the authored scene, not a running simulation. It does
  not survive power loss better than the file system's own `fsync` does. An engine started by the bridge stays until
  killed.
- The project lock does not stop an engine started on a directory inside or around the project.
- Memory: a scratch copy doubles the scene, each open transaction adds up to two forks. Not measured.
- `game.save` stops the game for 0.35 to 0.4 s when 64 authors all keep the most they may (1.4 to 2.5 ms as a rule, with small states): a
  game that takes in many scripts by others saves best at a pause in play.
- No job IDs, progress, Luau or profiling; Unix sockets only. Acceptance 1 is tested in two parts (`tests/nexus/mcp_test.cpp`,
  `tests/render/bridge_test.cpp`), and acceptance 6 has no Player to inspect: a test only checks that the runtime modules do not depend on nexus.

Network, left as it is: An open table can be told from other things on its port: two bytes that are not the length of a first message are closed
after 1 s, the two that are after 5 s. That somebody runs a table is not a secret on a home network, and closing every
failure late would make a wrong room code take 5 s to be told. See `network.md`.

## For the lead to confirm

- Public additions: `World::reserve_ids`, `JsonLimits::max_values`, `default_socket_path(project)`, a send timeout on
  `Client`, the `project` argument of `session.open`, `request_key`, `Error::detail`, `Engine::claim_project`,
  `nexus/project.h`, `overwrite` on `scene.save`.
- `set` replaces a component (absent fields take defaults), `patch` merges; `create` makes missing ancestors and
  always adds `Transform`; `sim.step` from stopped starts a paused run.
- `request_key` is forgotten when the engine exits.
