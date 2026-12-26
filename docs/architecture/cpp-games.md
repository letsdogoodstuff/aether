# Games in C++

C++ is the language for a game's code. TypeScript stays for menus, small scripts in scenes, what an AI writes during play,
and players' scripts. A project with a `game/` folder has its C++ built, loaded and watched by the engine.
macOS. Windows: written, never run (see [Windows](#windows)).

## Folder and build

- Every `.cpp` and `.c` below `game/`. `game/build.json` (all optional): `sources` (more folders or files), `include`,
  `defines`, `sanitize` (`"address"` or `"undefined"`), `optimize` (0 to 3, default 1). Paths are relative to `game/`.
  For an export, `files` and `not_packed` (below), relative to the project.
- Changed files only are compiled, six side by side; objects and libraries are in `.aether/game/`. The library is loaded on
  a worker and swapped in between ticks. A file is changed when its time differs from what the object was made from.
- While the game runs, the folder is looked at every 15 ticks. `game.build` builds now and says how it went;
  `game.status` has the errors with file and line. A mistake leaves the code from before running.
- Needs Apple's command line tools (`xcode-select --install`). A shipped game has no compiler: see Export.
- Flags that are always there: `-ffp-contract=off`, hidden symbols, libc++ extensive hardening (also in exports), and as
  errors: missing return, uninitialised, dangling, wrong format, deleting through a base without a virtual destructor.

An explicit `sources` list in `game/build.json` replaces the look through `game/`: list `"."` to keep it.

## Who may run it

Project code has full access to the computer, and a project may come from a stranger while an AI opens projects by itself.
So a project with `game/` is built only after the person at this computer has allowed it, once: `aether run` with a window
that may take the focus asks; otherwise `game.status` says that `aether run --trust-code` allows it. Projects made with
`aether new` are allowed. The list is in the user's folder for Aether (`AETHER_USER_FOLDER` moves it), by the project's path:
whatever is put at an allowed path later is allowed too. No command can allow a project. TypeScript is not affected.

## What a game is

`#include <aether/game.h>` and one `AETHER_GAME(game) { ... }`, which runs at each load and registers:
`on_tick`, `on_ui` (every event of every screen), `fn(name, ...)` for scripts and tools, `view(...)` for menus.
In a script: `game.call("buy", { cost: 3 })` and `game.read()`. `view` is what the menu shows, not the game's state: it is
asked at most once a tick, and the script converts all of it each time it reads.

Entities are handles whose numbers are never given out twice; a handle to one that is gone answers that it is gone. The
game gets no pointer into the engine: components are copied. `query`, many Transforms at once, any field by name, input,
pointer, `mesh`, `emit` to a script, and `call(command, json)` for every command a script may call (documents, sim, ...).
`motion(entity)` is how a body moves now, `velocity`, `angular` and `on_ground` in one answer without JSON; it is false for
what has no body. The bodies are brought up to date with what the tick has written before it answers, so read all first and
then write. `aether::kMaxLights` is how many lights are shown at once (256): the suns, then the others in the order in which
they were made; the ones beyond are not shown, and captures say how many.

Network: `on_net` (before `on_tick`, also while the game is paused) and `send`; hosting and joining are commands. A player
is known by `NetEvent::who`, comes again as `back` when their old connection was still held, and the table's id to keep
comes with `hosting` (`NetEvent::table`, ABI 4). A replay brings the same. Players' messages come at the pace
docs/architecture/network.md gives them, for C++ as for scripts. Seats are kept under `who`; the name is only shown:

    if (e.type == Type::hosting) campaign.table = e.table;  // keep it, and give it to net.host next time
    if (e.type == Type::join || e.type == Type::back) seats[std::string(e.who)].shown_as = e.name, send_table_to(e.peer);
    if (e.type == Type::message) play(seat_of(e.peer), e.text());  // e.peer is tonight's number; `who` is the person

Workers: `parallel(count, grain, f)` runs pieces at the same time, within the tick; of the engine only what reads answers
meanwhile. `later(ticks, work, done)` runs `work` beside the game. From `work` use `aether::log` and `aether::error` and
nothing else of the engine: `call`, `find`, `query`, `keep`, `text`, `instantiate` and whatever changes or sends are refused
there. `get`, `number`, `vec3`, `string`, `alive`, `tick` and `time` are not refused, but read a world that the game is
changing meanwhile: give `work` copies instead.
`done` is called on the game's thread exactly that many ticks later (waiting then, if it must), so a run repeats; a change of code finishes what is under way first, a new run
drops it, and a saved game does not hold it.

`text(path)` reads a file of the project once (catalogs, starting data). `instantiate(asset, parent, name, at)` puts a
model with its parts, skeleton and materials into the running world, a player's picked file (`user:...`) or a file of the
project (imported on first use, which holds that tick); scripts call `assets.instantiate`. What it makes is saved like
any entity. Before a change of scene give `prefetch(paths, why)` all the models it needs: they are asked for at once and read
side by side, no tick waits, and `instantiate` finds them there or waits only for what is left of its own. A path that cannot
be (no such file) is an error of its own in `why`, or in the log, and the others go on; a file that turns out damaged is
reported by `instantiate`. Call it as early as the scene is known, or directly before the first `instantiate`.
`pointer().height` is the picture's height in pixels.

Scripts by players and AIs: `game.author(who, name)` runs their JavaScript locked in, `on_author` hears what it sends
(`docs/scripting/authors.md`).

## State

Components and documents live in the engine. The game's own state is `game.keep<T>("name")`, **with T defined in a header**
(the engine warns when it finds the definition in a `.cpp`; it looks by text, so roughly). Old libraries are never
unloaded, so the object stays as it is through a change of code, however it is made (maps, strings, vectors).
When a header that the asking file includes has changed (or size or alignment): with `AETHER_FIELDS(T, a, b)` the fields
of the same name, size and type are carried over (flat types only); else `save(aether::Bytes&) const` and
`load(std::span<const std::uint8_t>)`; else it starts fresh. `game.status` says which.
The border between engine and game has a number (`AETHER_GAME_ABI`, 5 since version fifteen). Objects that were compiled for
another number are compiled anew by the next build, by themselves. A library with another number, as an exported game's that is
put beside a newer program, is refused with both numbers in the log and `game.status`; nothing of it is called.
Lost in a change of code: statics, and anything that runs old code still (virtual functions and stored lambdas of kept
objects call the code they were made with). A new run (restart, level, load) keeps nothing: **saved games do not hold
kept objects yet** (the log says so once, at the first save).

What a callback has captured is destroyed at a change of code and of level, when the registration ends (`release`). So a
kept object or a thread of your own must not point into a capture, and a `std::thread` there that is still joinable ends
the program. A registration that fails leaves the code before it at work with its own objects, until the next restart or
change of level, which registers anew and so tries the failing code again; what it asked of `later` is thrown away.

`game.restart`, `game.quit`, `game.load` and `game.load_level` never replace the run under your code: asked in a tick or
from any code of yours (a function called by `game.call`, `on_restore`, `done` of `later`), they happen when it has
returned, and the answer says so.

## Mistakes

An exception that leaves a registered function is caught in the library and reported; that function rests until the code
changes, the rest goes on. A bad memory access, an abort, a trap or a hang ends the engine's process: see below. The
sanitizers: `sanitize: "undefined"` loads into a normal engine; `"address"` only into an engine started with
`DYLD_INSERT_LIBRARIES=$(clang++ -print-resource-dir)/lib/darwin/libclang_rt.asan_osx_dynamic.dylib` (the guard's crash
record is then off: the sanitizer says more).

## Export

`aether export` builds the C++ for release (at least -O2, no folder names of the developer's computer in it) and puts it
into the application, signed with it: a player needs no compiler and is asked nothing. The export compiles code, so the
project must be allowed as for a run (`--trust-code`). macOS: `Contents/Frameworks/game.dylib`, Windows: `game.dll` beside the program; its symbols stay in
`.aether/export/symbols/`.

**Files that only the code names.** An export takes what scenes and scripts name. For the C++, `game/build.json` lists:

    "files": ["data", "art/title.png"],   packed, files and folders (folders cover names put together at run time)
    "not_packed": ["settings.json"]       names in the code that are no file to pack, such as one the game writes

Every string written in `game/` (and in its include folders inside the project) is looked at. One that is a file of the
project, or a folder written with a `/`, and would not be packed stops the export, as does one with the ending of an asset
that the project does not have, and a listed path that is not there. The message gives file, line and the line for
`build.json`, ready to copy. Never packed: what is outside the project or behind a link that leads out of it, folders
that begin with a dot (snapshots, reports), saved games, the list of allowed projects. A run from the project logs once
a file that `text`, `instantiate` or a command is given and an export would leave out; an exported game logs a name it
does not have.

## Crashes: the guard

`aether run` on a project with `game/`, macOS. `--no-guard` (or `AETHER_NO_GUARD=1`) switches all of it off, for a
debugger.

**Snapshots.** While the game plays: every 5 seconds, at `game.checkpoint()` and, with scripts by others
in the game, after a saved game (at most two a second), and at the end. In
one: what `game.save` holds, and what `keep` holds: by `AETHER_FIELDS`, or else what `save` writes; a type with neither
is named in the log and starts fresh. In `<project>/.aether/guard/`, written off the game's thread (to a file beside it,
then renamed), the last two kept, damaged ones passed over. `game.on_restore(f)` runs after one has been put back, for
what is made anew (meshes built by code). `keep` in `AETHER_GAME` itself or in `on_restore`, so that the object is there
when that runs. A later build reads them by the rules above; `load` returns false for bytes it does not know, and that
object starts fresh with one line.

The game's thread only copies what the snapshot is made of (the two worlds, the physics record, what scripts and `keep`
hold); the thread that writes it turns the copy into the file, while the game goes on and changes what was copied. There
is never a second one at work: a snapshot that falls due while the last is still being written is taken at the first tick
after that, and no tick waits (only the closing one does, and `game.recover`). `game.save` is as before: it answers when
the file is there.

The triangles that colliders take from meshes the code has made (`game.mesh`) lie beside the snapshots, as
`piece-<hash of the content>.mesh`, 12 bytes a vertex and 12 a triangle. Each is written once, not again until it changes, and
goes with the last snapshot that names it. So when `on_restore` runs, the bodies are where they were, on that ground or in the
air above it, and the same triangles made again leave them so. A piece that is gone or damaged is named in the log with its
mesh; the bodies then keep their places and velocities, contacts are found anew, and whoever is under way by `nav.go` sets off
again.

**With a window** a small process above the engine starts it again: the newest snapshot; if it crashes again before it
has played 30 seconds, the one before; then without what the C++ kept; then it stops and says where the report is. It
also stops when trouble begins at one place (function, or address in the library) for the third time in a sitting, however
long it played in between; the crashes of one trouble count once. Never
round and round, only snapshots of the same run, and nothing that may still be gone back to is removed. What it has started again
runs without the scripts of others than the game's makers, whoever's fault the crash was ([authors.md](../scripting/authors.md)). A crash or hang
while the game ends (window closed, asked to stop) starts nothing. The new window is where the old one was, with its size,
full screen and render mode. The player sees one line: what crashed and how far back the game is. At the next start, a
window that may take the focus offers to go on where the last run ended.

**At a table** the host's opens again under the same room code (held in memory only). Its players have lost it and join
again by hand, under new numbers: after the restore the game hears `leave` for every player of the snapshot. A run that
was a player's hears `lost`.

**Without a window** (`--headless`, and so everything a tool or test drives) nothing starts again by itself: the process
ends with code 86, `aether call` and the MCP bridge answer the command in flight with the crash, `game.status` shows it,
and `game.recover` in a new engine goes back. `--guard` asks for the restarts there too.

**The report** (`.aether/guard/report.json`): what, function and line (from `atos`, so from a developer's machine), the
stack, the tick, the snapshot, seconds lost, and the actions and pointer of the last ticks. No typed text, chat, names or
room code. It is sent nowhere.

Limits: a snapshot is put back *without* replaying the inputs since, or the same crash would come back. Memory may have
been damaged before the crash and a checksum cannot see it: going back further is the only remedy. A hang is 10 seconds
in the game's code (`AETHER_HANG_SECONDS`): in one callback, or waiting for work of `later`. `call` and `instantiate` are
not counted, the other short engine functions are. Time in which the computer slept is not. Work of `later` that is under way,
and scripts' and the network's own state beyond what a saved game holds, are not in a snapshot.

**In an exported game** the guard is the same, started from the Finder. Snapshots and the report are in the user's Aether
folder, `~/Library/Application Support/Aether/games/<id>/.aether/guard/`. A player's computer has no `atos`: the report
names functions, not lines (the developer keeps the symbols; the report does not yet carry what would turn
its addresses into lines with them). `--ticks` runs (checks) are not restarted unless `--guard` is given.

Code is compiled only from the project's own folder, never from a save or a player's file; `game.build` needs the
permission `code`.

## Windows

**Written from Microsoft's documentation, never run.** What a game does is the same; this differs:

- To make a game: Visual Studio 2026 or its Build Tools with "Desktop development with C++" and the component "C++
  Clang Compiler for Windows": the engine itself needs its clang-cl 21, and whether a game builds with an older one is
  not known. Games are built for the same processors as the engine (AVX2, [overview.md](overview.md)). `clang-cl` is
  looked for in PATH, in Visual Studio, and in `%ProgramFiles%\LLVM\bin`; if it is nowhere, the answer of the build
  says so. Players need none of it, only the runtime that the export brings.
- Windows locks a library that is loaded, and its `.pdb`. So each build has a new name here as on macOS,
  `.aether/game/game-<process>-<n>.dll`, and the next build removes those of processes that are gone.
- The guard: a stack that runs out is a "bad memory access" as on macOS, for the 64 KB that each thread running the game
  keeps back. A C++ exception that nobody catches, a wrong argument to the C runtime, a call of a pure function and a heap found
  damaged are an "abort". **`__fastfail`, `RaiseFailFastException` and the runtime's own check of the stack pass every handler by**: there is no record,
  only the exit code, and the one above starts the game again as after any other crash.
- Another thread writes the record, into a file that is open (and hidden from others) since the start. If the crash
  has stopped it too, the process ends after 5 seconds without one.
- A hang: the game's thread is stopped wherever it is. If it holds the lock that finding its callers needs, the record has
  no stack.
- Function names and lines come from the `.pdb` beside the library, never from a server. An exported game has none: the
  report has an address in `game.dll`. A function that takes something is written `name(...)`.
- The game is in a job with the process above it: if that one is killed, the game ends too. What the game started (a browser)
  goes on. On macOS the game goes on alone. Where a job of somebody else's allows none inside it, Windows is as macOS.
- Asked to stop, a game has 10 seconds; then the process above ends it. On macOS SIGTERM ends an exported game at once.
- A crash while the program's libraries are being unloaded, at the very end, leaves no record and starts nothing again.
- No window of the system appears, in a release build; a debug build sends what the runtime would show to stderr. Whether Windows still files a report of its own for a `__fastfail` is to be looked at.
- `sanitize` is refused. A mistake that Microsoft's hardened library finds ends in `abort()`, as on macOS.

## To come

A recording of a run in which the code was swapped is refused at replay (`code_swapped` in `sim.recording`); replaying
across a swap would need each version of the code. For the guard: players of a crashed host joining again by themselves.

## Measured

M4 Mac mini, 2026-12-24, one run each, machine in use. A change of one `.cpp` in 45,000 lines (40 files and yyjson):
compile 0.33 s at -O0, 0.84 s at -O1, 1.27 s at -O2; link 0.05 s; load 0.2 s, off the game's thread. All of it: 3.8, 10.4,
16.2 s. Hardening: about 7 % on a loop of nothing but indexing.
10,000 Transforms read and written from game code: 0.45 ms. A menu that reads a view of 1,000 things every tick: 0.50 ms a
tick (0.015 ms without reading).
A snapshot on the game's thread, in a copy of a game of 570 entities (25 in one headless run, load average 6.6, its board
not in them): median 2.8 ms, most 8.1 ms; 174 kB.
With eight pieces of made ground at rest (42,432 triangles, 120 things): 1.7 ms, and 11.8 ms with 500 falling crates, which
may show as a stutter (not looked at); the pieces are 774 KB, written once (2026-12-25, medians, alone in the queue).
Since then only copying is left on the game's thread. The same made ground, headless, alone in the queue (2026-12-25,
medians of 21): 0.27 ms with 110 crates and 0.80 ms with 500, against 8.0 and 23.2 ms just before the change in the same
runs' setup. The first snapshot of a run and the closing one are longer (the closing one is written out on the game's
thread). Until the file is written the copy holds about 1.8 MB at 500 crates, 2.5 MB at most.
