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

## What a game is

`#include <aether/game.h>` and one `AETHER_GAME(game) { ... }`, which runs at each load and registers:
`on_tick`, `on_ui` (every event of every screen), `fn(name, ...)` for scripts and tools, `view(...)` for menus.
In a script: `game.call("buy", { cost: 3 })` and `game.read()`. `view` is what the menu shows, not the game's state: it is
asked at most once a tick, and the script converts all of it each time it reads.

Entities are handles whose numbers are never given out twice; a handle to one that is gone answers that it is gone. The
game gets no pointer into the engine: components are copied. `query`, many Transforms at once, any field by name, input,
pointer, `mesh`, `emit` to a script, and `call(command, json)` for every command a script may call (documents, sim, ...).

## State

Components and documents live in the engine. The game's own state is `game.keep<T>("name")`, **with T defined in a header**
(the engine warns when it finds the definition in a `.cpp`; it looks by text, so roughly). Old libraries are never
unloaded, so the object stays as it is through a change of code, however it is made (maps, strings, vectors).
When a header that the asking file includes has changed (or size or alignment): with `AETHER_FIELDS(T, a, b)` the fields
of the same name, size and type are carried over (flat types only); else `save(aether::Bytes&) const` and
`load(std::span<const std::uint8_t>)`; else it starts fresh. `game.status` says which.
Lost in a change of code: statics, and anything that runs old code still (virtual functions and stored lambdas of kept
objects call the code they were made with). A new run (restart, level, load) keeps nothing: **saved games do not hold
kept objects yet.**

## Mistakes

An exception that leaves a registered function is caught in the library and reported; that function rests until the code
changes, the rest goes on. A bad memory access ends the engine. The sanitizers: `sanitize: "undefined"` loads into a
normal engine; `"address"` only into an engine started with
`DYLD_INSERT_LIBRARIES=$(clang++ -print-resource-dir)/lib/darwin/libclang_rt.asan_osx_dynamic.dylib`.

Project code has full access to the computer. It is compiled only from the project's own folder, never from a save, a
download or a player's file; `game.build` needs the permission `code`.

## To come (patch 2), and what will not work as one might hope

A small guard process that starts the engine again after a crash, snapshots, a report with the game's function and line,
swaps in recordings, export. Its limits: (a) a snapshot is restored *without* replaying the inputs since, or the same crash
comes back; they go into the report. (b) Memory may be damaged before the crash and a checksum cannot see it; going back
further is the only remedy. (c) A kept object can be snapshotted as bytes only if it is flat; with vectors or strings the
game must give `save` and `load`. (d) The window belongs to the process that crashed: it closes and opens again.
(e) A hang is counted only inside game code, or loading and a debugger would count. (f) Function and line need the debug
files: a developer has them, a player's report holds addresses to be looked up there. (g) A guard in an exported `.app`
(Dock icon, store launchers) is unvalidated.

## Measured

M4 Mac mini, 2026-12-24, one run each, machine in use. A change of one `.cpp` in 45,000 lines (40 files and yyjson):
compile 0.33 s at -O0, 0.84 s at -O1, 1.27 s at -O2; link 0.05 s; load 0.2 s, off the game's thread. All of it: 3.8, 10.4,
16.2 s. Hardening: about 7 % on a loop of nothing but indexing.
10,000 Transforms read and written from game code: 0.45 ms. A menu that reads a view of 1,000 things every tick: 0.50 ms a
tick (0.015 ms without reading).
