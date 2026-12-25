# Scripts by others

A player's script, or one that an AI writes while people play. Not the game's own: those are C++ (`game/`) and TypeScript
(`scripts/`), written by whoever makes the game, and can do whatever the game can.

A script by somebody else is **JavaScript**. There is no compiler in a shipped game, and TypeScript is refused with a line that
says so. The game takes it in and says whose it is. What an AI game master writes goes the same way, as an author of its own.

**Who an author is: for a player the `who` that `on_net` brings, never the name.** Memory, budget, files, the area on the screen and the
host's `off()` are kept under it, and so should be whatever the game itself lets an author do. Anybody can take another's name, and
nobody another's `who` (`docs/architecture/network.md`). The name is given beside it and only shown. For an AI that the host started
any word of the game's own will do, as `"gm"`; no `who` looks like that.

```cpp
game.on_author([&](const aether::AuthorMessage& m) {   // what a script sent. Check it as you check what a player sends
    if (m.name == "roll") roll_for(m.author, m.data["sides"].number());
});
aether::Author ann = game.author(seat.who, seat.name);  // both from on_net, `join` or `back`
ann.area(0.75f, 0, 0.25f, 0.4f);                       // where in the picture her scripts' ui() may show
if (const aether::Text done = ann.load(figure, source); !done.ok()) tell(ann, done.view());
ann.send(figure, "turn", [](aether::Out out) { out.object().number("round", 3); });
ann.off();                                             // the host's switch
```

TypeScript has the same as `authors.load / file / unload / send / area / status` and `on_author(message)`, tools as `author.*`.
The switch, the release of files and the budget are not for scripts: a menu asks the game's C++ for them.

What the author writes:

```js
export default script({
  state: { turns: 0 },
  on_message(name, data) { if (name === "turn") { this.state.turns++; game.send("roll", { sides: 20 }) } },
  update(dt) { find("lamp").transform.position = [0, 2 + Math.sin(this.state.turns), 0] },   // below its own entity
  ui() { return ui.button("Roll", { name: "roll" }) },
  on_ui(event) { game.send("roll", { sides: 20 }) },
})
```

## What it may do

- See its own entity and what is below it. Paths start there (`"."` is itself). Everything else does not exist for it.
- Change there: `Transform`, colour and brightness of point, spot and rect lights, `MeshRenderer.visible`. No names of files, no
  camera, no `Script`. An animation or a sound it asks the game for. What it may move, and how far, is below.
- Send to the game: `game.send(name, data)`, 50 in a tick, 4 KB each. Hear what the game sends it.
- Show a screen in the area the game gave its author. The engine writes `SCRIPT BY`, the beginning of
  the author's `who` and their name above it. Behind the
  game's own screens, never a menu, no pictures, no fonts, no secret fields. Without an area it shows nothing. Give it at least 200 pixels
  in width: in a much narrower one that line is cut off, and nobody can read whose it is. **Only the pointer
  reaches it**: no key and no pad goes there or presses anything there, and while a menu of the game is open nothing does. Only
  somebody who clicks into a field there types into it, and the engine writes `KEYS GO TO THE SCRIPT BY` and the name at it for as long. Tab,
  Escape, a click elsewhere, a menu of the game and a field of the game that asks for the keyboard (`autofocus`) take it back.
  A tool that presses or types without naming an entity means the game's screens.
- Import its author's own files (`author.file`) and the project's script files that the game releases (`author.release`), with
  what those import. In an exported game a released file has to be one that the export has taken in: name it in the export's
  `include` if no scene and no script names it.
- `console`, `Math.random` and `Date` as in the game's scripts. No `aether`, `net`, `scene` or `input`.

## What it may move

A turn that breaks one of these changes nothing at all in that tick. It counts as an error, and the log says which entity and why.

- **Within the world.** Positions within 10,000 m and scales of 0.001 to 100, in its own numbers and as they come out in the world,
  for everything below what it moves. What the game itself has put farther out, or scaled beyond that, may stay or come back.
- **Nothing solid that stands still.** What has a `Collider` and no `RigidBody` is scenery. Give it a kinematic `RigidBody` if an
  author may move it. A collider that is a part of a body above it stays where it is on that body. A terrain stays where it is.
- **No other shape.** The scale of what is solid stays. So does its turn below something of uneven scale. If the mesh that is seen is
  also what is solid, the game decides whether it is seen.
- **Not too much.** 4,096 entities in a tick, with everything below them. An author who has more than 32 bodies that physics moves,
  at and below all of their entities, may move none of them.

The reason is work that no budget sees: physics and the walkable areas would have to build all of that anew. A heap of bodies in one
place costs about the square of their number: 32 of them 3 ms a tick, 100 of them 16 to 37 ms (measured on a Mac mini M4). **The 32 are
for one author. If many players have bodies, give those a `layer` and a `mask` by which they do not meet one another.**

## What it costs

| | |
|---|---|
| memory | 8 MB for all scripts of one author, one heap. Whoever holds more is ended at the next loop turn or call, and the author's scripts are off until the game loads one again. Garbage does not count |
| one thing | a text or buffer 2 MB (a million characters), an array 262,144 values, a program handed to `new Function` 64 KB, a regular expression 8 KB: longer ones are refused with an error |
| calls within calls | a few hundred deep: 256 KB of the stack. Whoever comes to its end is ended there, no `catch` sees it, and the author's scripts are off until the game loads one again. How deep that is differs between computers, so no script gets to know it |
| work in a tick | 1,000 steps an author, 2,500 all together, after the game's own scripts; a game may raise both. Whoever had no turn goes first in the next tick |
| one call | half of the author's steps |
| reading a script | 5,000 steps, 50 ms of processor time. Over 50 ms in a short time for one author, or 1 s for all, `load` is refused and says in how many ticks it may be tried again; each tick makes up for 1 ms, for all together 2.5 |
| what steps do not count | over 20 ms of processor time in one tick: the author's scripts are off until the game loads one again. Less: the author waits until it is made up for, and after 8 ms all others do. A call that is under way ends a little later, so one tick can cost more than 20: up to 33 ms measured on a Mac mini M4. Windows counts processor time in steps of about 16 ms, and may be as late again (estimate, not measured) |
| scripts, files | 16 scripts, 32 files, 64 KB each, 256 KB of files together; 64 authors. One without a script, a file or an area does not count, and their errors are forgotten |
| log | 10 lines a second, each with the author's name in front |

A call that fails is skipped; one that keeps failing rests for a second. The game's own scripts notice none of it.

An author's turn counts as a whole. If the clock has to end it, nothing that it changed in that tick is kept.

Saving gives a script no turn. What it keeps in `this.state` is read without asking it: numbers, texts, lists, plain objects,
`Map`, `Set`, `Date` and typed arrays. With anything else in there (a function, a class, a `Proxy`, a getter) the script begins anew
in the loaded game, and the log says so when it is saved. The same goes for what is over 256 KB as text, for all scripts of an
author together, or takes more than 5,000 steps to read. `author.file` is for what is loaded after it: a script that runs keeps the
files that it was loaded with, in saved games too, and those count towards the author's 256 KB of files.

The guard's snapshots (a game with C++, every few seconds) read nothing of that while the game is played: they hold authors' scripts
with what the last saved game has of their state, and one follows every saved game within half a second. A saved game that the host asks for waits for all of them, and they share 320 ms of processor time:
each has up to 50 ms, and what one leaves is for the rest. Whoever is not through by then is in it with what they kept before, or begins anew.
A state that is just let through takes about 15 ms to read, on a busy computer twice that (measured with states made for it, on a Mac mini M4).

## The host

`author.status` (C++: `status()`) has errors, memory and time of an author. **`ms` and `memory_mb` differ from computer to
computer: show them, decide nothing by them**, or the run no longer repeats. `off()` lasts over runs and starts, for a player as long as the
game opens the table with its id, because `who` is another at every table (`.aether/authors_off.json`); if that file cannot be read, everybody is off. `aether run --authors-off`, and `--authors-off` given to an exported game, starts with everybody off.
At a network table these scripts run on the host only. Players get what comes of them, never the code.

Recordings and saved games hold the scripts themselves. In a replay what was loaded, what failed, and whom the clock, the memory or the end of the stack
held back or switched off happens at the same ticks. It is built to do so on another computer too; measured is one Mac only. A record or a saved game that somebody has altered gives an author no more
than the limits above: such a saved game is refused, and in such a replay the first script that runs for 2 s ends all of them.

**When the game crashes** (a game with C++, on macOS): the guard starts it again from a snapshot, without these scripts, whoever's fault
it was. The player is told: "Scripts by other players are off until the game is started anew." That holds for the whole sitting, also if the game itself switches somebody on. It is not the host's `off()`: saved
games keep these scripts with their state, and the next start has them again. To keep somebody out for good there is `off()`.
If that start goes back to the snapshot, they go on from what the last saved game before that snapshot has of their state, and begin
anew if there was none; so a game that saves by itself now and then does them a service. `status()` says why they are off. What they have changed in the world stays changed: a game that stumbles over that crashes again without them, and the
way out is an older saved game. So the game should check what stands below an author's entity as it checks a message.

## What this does not protect from

**Before strangers can share scripts, they have to run in a process of their own.** That is a condition, not a plan for later.
Until then it is for people who know each other, and for an AI that the host started. The reasons:

- **A mistake in the JavaScript engine.** Everything above is kept by QuickJS (quickjs-ng 0.18, in C). Such engines have had
  mistakes that let a script write where it must not; whoever knows one has the whole program and what its user may do. Only
  a process without rights closes that.
- **A crash.** For the same reason: a script that brings the engine down takes the game with it. In a process of its own it
  would only take itself. In a game with C++, on macOS, the guard goes on without these scripts, see above. Elsewhere there is no
  guard: there it is `--authors-off`.
- **What the game does with a message.** If `on_author` does what it is told without checking, the script can do it.
- **What people believe.** A script can write anything in its area. The engine puts `SCRIPT BY` and the author's name above it, but
  the text may still lie. A name has no hidden characters and no line breaks, but letters of other alphabets can look like others
  ("аnn" with a Cyrillic а). That is why twelve characters of `who` stand before it: `SCRIPT BY 3fa9 c1d2 77be Ann`. They are for
  people to compare, so decide nothing by them, only by the whole `who`. To find a key that begins like another's by twelve would
  take a Mac mini about 18 years (estimate, from 500,000 keys a second measured), a graphics card far less.
- **Up to about 35 ms, once.** A script that hides its work from the counting holds up one tick by that, or by 50 ms as it is loaded,
  and is then off. What it used is made up for by waiting, also when the game loads it again. Many authors together, all new, can
  hold up one tick by up to 1 s as they are loaded.
- **Many bodies in one place**, if many authors work together and the game lets their bodies meet: see above.
- **What a released file gives.** It runs with the author's rights, but its text is the author's to read.
