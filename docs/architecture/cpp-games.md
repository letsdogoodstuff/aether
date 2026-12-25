# Games in C++

C++ is the language for a game's code. TypeScript stays for menus, small scripts in scenes, what an AI writes during play,
and players' scripts. A project with a `game/` folder has its C++ built, loaded and watched by the engine.
macOS only so far: Windows needs a loader and a compiler driver and is unvalidated.

## Folder and build

- Every `.cpp` and `.c` below `game/`. `game/build.json` (all optional): `sources` (more folders or files), `include`,
  `defines`, `sanitize` (`"address"` or `"undefined"`), `optimize` (0 to 3, default 1). Paths are relative to `game/`.
- Changed files only are compiled, six side by side; objects and libraries are in `.aether/game/`. The library is loaded on
  a worker and swapped in between ticks. A file is changed when its time differs from what the object was made from.
- While the game runs, the folder is looked at every 15 ticks. `game.build` builds now and says how it went;
  `game.status` has the errors with file and line. A mistake leaves the code from before running.
- Needs Apple's command line tools (`xcode-select --install`). A shipped game has no compiler; putting the library into
  an export is patch 2.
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

Network: `on_net` (before `on_tick`, also while the game is paused) and `send`; hosting and joining are commands. A player
is known by `NetEvent::who`, comes again as `back` when their old connection was still held, and the table's id to keep
comes with `hosting` (`NetEvent::table`, ABI 4). A replay brings the same. Players' messages come at the pace
docs/architecture/network.md gives them, for C++ as for scripts. Seats are kept under `who`; the name is only shown:

    if (e.type == Type::hosting) campaign.table = e.table;  // keep it, and give it to net.host next time
    if (e.type == Type::join || e.type == Type::back) seats[std::string(e.who)].shown_as = e.name, send_table_to(e.peer);
    if (e.type == Type::message) play(seat_of(e.peer), e.text());  // e.peer is tonight's number; `who` is the person

Workers: `parallel(count, grain, f)` runs pieces at the same time, within the tick; of the engine only what reads answers
meanwhile. `later(ticks, work, done)` runs `work` beside the game and calls `done` on the game's thread exactly that many
ticks later (waiting then, if it must), so a run repeats; a change of code finishes what is under way first, a new run
drops it, and a saved game does not hold it.

`text(path)` reads a file of the project once (catalogs, starting data). `instantiate(asset, parent, name, at)` puts a
model with its parts, skeleton and materials into the running world, a player's picked file (`user:...`) or a file of the
project (imported on first use, which holds that tick); scripts call `assets.instantiate`. What it makes is saved like
any entity. `pointer().height` is the picture's height in pixels. An export does not yet carry files that only the code
names (export of C++ games is patch 2).

Scripts by players and AIs: `game.author(who, name)` runs their JavaScript locked in, `on_author` hears what it sends
(`docs/scripting/authors.md`).

## State

Components and documents live in the engine. The game's own state is `game.keep<T>("name")`, **with T defined in a header**
(the engine warns when it finds the definition in a `.cpp`; it looks by text, so roughly). Old libraries are never
unloaded, so the object stays as it is through a change of code, however it is made (maps, strings, vectors).
When a header that the asking file includes has changed (or size or alignment): with `AETHER_FIELDS(T, a, b)` the fields
of the same name, size and type are carried over (flat types only); else `save(aether::Bytes&) const` and
`load(std::span<const std::uint8_t>)`; else it starts fresh. `game.status` says which.
Lost in a change of code: statics, and anything that runs old code still (virtual functions and stored lambdas of kept
objects call the code they were made with). A new run (restart, level, load) keeps nothing: **saved games do not hold
kept objects yet** (the log says so once, at the first save).

## Mistakes

An exception that leaves a registered function is caught in the library and reported; that function rests until the code
changes, the rest goes on. A bad memory access, an abort, a trap or a hang ends the engine's process: see below. The
sanitizers: `sanitize: "undefined"` loads into a normal engine; `"address"` only into an engine started with
`DYLD_INSERT_LIBRARIES=$(clang++ -print-resource-dir)/lib/darwin/libclang_rt.asan_osx_dynamic.dylib` (the guard's crash
record is then off: the sanitizer says more).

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
and scripts' and the network's own state beyond what a saved game holds, are not in a snapshot. **Exported games do not
carry C++ yet, so there is no guard in an exported `.app`.** Windows: none.

Code is compiled only from the project's own folder, never from a save or a player's file; `game.build` needs the
permission `code`.

## To come

Export of games with C++ (with the files that only code names), and swaps in recordings. For the guard: players of a
crashed host joining again by themselves.

## Measured

M4 Mac mini, 2026-12-24, one run each, machine in use. A change of one `.cpp` in 45,000 lines (40 files and yyjson):
compile 0.33 s at -O0, 0.84 s at -O1, 1.27 s at -O2; link 0.05 s; load 0.2 s, off the game's thread. All of it: 3.8, 10.4,
16.2 s. Hardening: about 7 % on a loop of nothing but indexing.
10,000 Transforms read and written from game code: 0.45 ms. A menu that reads a view of 1,000 things every tick: 0.50 ms a
tick (0.015 ms without reading).
A snapshot on the game's thread, in a copy of a game of 570 entities (25 in one headless run, load average 6.6, its board
not in them): median 2.8 ms, most 8.1 ms; 174 kB.
