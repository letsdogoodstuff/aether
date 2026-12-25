# Network play

One host and up to 16 players. Players talk to the host alone; the host decides what happens and tells them. Messages of
up to 4 MiB, text or bytes, arrive whole and in order, or the connection ends.

## Parts

- `engine/net`: the table (`aether/net/session.h`) and what carries it. No engine types, so it is tested and fuzzed
  alone. `tcp_carrier()` is what an engine has; `memory_carrier()` joins two engines in one process, for tests.
- `aether/net/link.h`: the protocol of one connection, without the socket.
- `commands_net.cpp`: `net.host`, `net.join`, `net.leave`, `net.send`, `net.peers`, for scripts and tools.
- A game asks for the network in its project: `network.json` `{"enabled": true, "port": 47800}`. Without it, `net.host` and
  `net.join` are refused.

## Ports and listening

**Nothing listens unless `net.host` is called**, by a script or a tool, in a project whose `network.json` allows it. A
table listens at TCP port **47800** unless `network.json` says another, and `net.join` uses the same when the address
names none. It listens at 127.0.0.1 and ::1 only, and only these (and `localhost`) can be joined: until connections are
encrypted and a room code is asked for, the engine has no call that opens to, or connects to, another machine.

An exported game can host too, so its program asks the system for a listening socket, which it did not before. The check
`player_program_takes_no_commands` holds it to that one: it has neither the command server nor its listener.

## The protocol

A frame is 4 bytes of length (least first), one byte of kind and the body. A player says hello (`AENT`, version, name);
the host answers welcome (the player's number, its name) or refuse. Then text (UTF-8), bytes, bye (why) and ping.

- A frame longer than 1 KiB before the welcome, or 4 MiB after it, ends the connection as soon as its length is read.
- Anything out of turn or malformed ends the connection.
- A connection that is not at the table within 5 s is closed. Eight such are kept at most, the newest.
- A ping when nothing was said for 5 s; 15 s without a byte and the other side is gone.
- A player may send 1000 frames at once and 200 a second after that; beyond that, and while more than 16 MiB or 4096
  events wait to be picked up, the host stops reading, and TCP makes the sender wait.
- One who does not take what is sent, so that more than 16 MiB wait for them, is dropped.

## In the simulation

- A carrier only queues. At the start of a tick the run takes up to 64 events or 4 MiB, records them with the inputs, and
  scripts hear them in `on_net` before their `update`. What a script sends leaves after the call.
- Nothing about a connection is an error in a script: that it is open, that it failed or ended are events, so a replay
  takes the same way through the game.
- A run whose inputs bring network events (`sim.input`, as `sim.recording` returns them) is a replay: `net.host` and
  `net.join` open nothing and what is sent goes nowhere.
- **While the game is paused** (`game.pause`) `on_net` runs, in every script, `always` or not: a chat goes on, and a player
  who leaves is noticed. What it changes in the world, it changes, at the tick at which the event arrived; physics,
  animation and `update` stand. Messages it posts to scripts that stand are dropped.
- The table outlasts `game.load_level` and `game.load`. `sim.reset`, `game.restart`, stop and quit leave it. A saved game
  does not hold it.
- Who is at the table is part of `sim.hash` while there is one.

## Limits

16 players, 4 MiB per message, 16 MiB waiting for one side, 64 events and 4 MiB per tick,
256 MiB of events in one record.
