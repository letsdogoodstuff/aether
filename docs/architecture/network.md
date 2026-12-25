# Network play

One host and up to 16 players. Players talk to the host alone; the host decides what happens and tells them. Messages of
up to 4 MiB, text or bytes, arrive whole and in order, or the connection ends.

## Parts

- `engine/net`: the table (`aether/net/session.h`) and what carries it. No engine types, so it is tested and fuzzed
  alone. So far one carrier: `memory_carrier()`, for two engines in one process.
- `commands_net.cpp`: `net.host`, `net.join`, `net.leave`, `net.send`, `net.peers`, for scripts and tools.
- A game asks for the network in its project: `network.json` `{"enabled": true, "port": 47800}`. Without it, `net.host` and
  `net.join` are refused.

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

16 players, 4 MiB per message, 16 MiB waiting for one side (who is slower is dropped), 64 events and 4 MiB per tick,
256 MiB of events in one record.
