# Nexus: command server, client protocol, CLI and MCP bridge

Implements [command-api.md](command-api.md) on the scene core. Confirmed by the lead on 2026-12-22, independent review pending (see the end).

| Target | Contents |
|---|---|
| `aether_protocol` | framing, socket path, blocking client; depends on core only |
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
`$AETHER_SOCKET`, else `/tmp/aether-<uid>/engine.sock`; mode 0600, peer uid checked, one engine per path (lock file).

    request  {id, cmd, args, session, txn, dry_run, timeout_ms}
    success  {id, ok: true, result, affected, affected_total, revision, warnings}
    failure  {id, ok: false, error, revision}

`affected` lists at most 1,000 IDs. A client is disconnected for a frame over 32 MiB, over 256 MiB of unread
responses, or 30 s without progress; 32 clients at most, 64 requests queued per client.

## Commits, transactions, undo

- Every change (direct command, commit, undo, redo, restore, `sim.keep`) becomes per-entity before/after records
  applied by one `World::apply`. A failed or dry-run batch leaves content and revision alone, but uses up entity IDs.
- A transaction holds two forks of the scene: an untouched base and a private overlay. Commit compares the authored
  world's versions with the base's, per component, parent link and entity, for everything read or written; version
  numbers of the overlay are never compared. Structure is checked by applying the result to a scratch copy.
- A conflict reports base, current, proposed and the writing session, and **closes the transaction** (rolled back).
  Queries do not protect against entities created afterwards that would have matched (phantoms).
  Closing it is accepted for now; Stage 5 should let an agent keep the transaction and resolve only the conflicting
  components.
- Undo and redo are new commits, refused if a value they would replace has changed since. Stacks are per session.
- Transactions expire after 600 s idle (16 open at most) and roll back when their connection closes. So
  `aether call --txn` cannot span separate invocations.
- Journal: 1,000 entries or 250,000 entity changes, oldest dropped first. Snapshots: 64, copy-on-write.
- `scene.load` and `scene.new` clear journal, undo, snapshots and transactions; with unsaved changes or open
  transactions they require `discard: true`.
- Scopes (`session.open`): `scene.write[:/path/**]`, `project.write`, `sim.control`; default everything.
  Session names attribute changes; they are not a security boundary.

## Recovery after a crash

While the authored scene has unsaved changes, a copy is kept in `<project>/.aether/recovery.scene`: one header line
(revision, time, scene path, entity count, length, checksum), then a scene document. A writer thread builds it from an
immutable `Snapshot` and replaces it atomically; it is removed once the scene is saved, discarded, or the engine exits
cleanly with nothing unsaved. The user's scene files are never written except by `scene.save`.

- **What a kill can lose:** the changes of the last `max(delay, write) + write`, where `write` is the time to write
  one copy and `delay` is 1 s, shrinking to 0.1 s as writes slow down. That is at most 2 s while a write takes under
  0.9 s, and two writes plus 0.1 s beyond that (an unoptimised build takes 1.3 s per 100,000 entities). A command
  that blocks the world thread adds its own duration.
- On start the file is loaded as the authored world, marked unsaved. One that cannot be read is renamed to
  `recovery.unreadable-<time>.scene` and the scene starts empty. `recovery.discard` or `run --discard-recovery`
  throws recovered work away.
- One engine per project holds the file (`.aether/lock`); a second runs without recovery and says so. An unwritable
  project is reported the same way and the engine carries on.
- Each session gets `engine_restarted` once in `warnings` (after a crash, a restored file, or when its client saw
  another instance): what was recovered and its age, and that history, snapshots, transactions and simulation are
  gone. The bridge repeats it in words. `status.recovery` shows the state.

## Simulation

`sim.play` forks the authored world; `pause`, `step N` and `reset` act on the fork. Edits during play apply to the
authored world and are forwarded to the fork, except components the simulation has written. `sim.keep` commits chosen
simulated values back. There are no real systems yet; tests register a `SimSystem`.

## MCP bridge

Targets revision 2026-07-28 of the specification (https://modelcontextprotocol.io/specification/2026-07-28): stateless
requests with `_meta`, `server/discover`, newline-delimited stdio. Older clients get the `initialize` handshake.
Tools: `aether_status`, `aether_describe`, `aether_query`, `aether_apply`, `aether_txn`, `aether_sim`,
`aether_command`. Tools for features that do not exist are not listed.

The bridge starts the engine when none answers (log in `<socket>.log`); the engine outlives it. If the connection is
lost mid-request, queries are retried; a change is not, and the error says it may or may not have been applied.

## Measured

Release build, Apple M4, macOS 26.6.1, Apple clang 21, 2026-12-22, other agents building (load average 4–7):
`tools/heavy.sh build/release/tests/nexus_bench`. One run; round trips are over the socket.

| Operation | Time |
|---|---|
| `status` round trip, small scene | median 0.022 ms, p99 0.041 ms |
| `entity.create` round trip, small scene | median 0.016 ms, p99 0.022 ms |
| `scene.apply`, 100,000 creates (10.9 MiB request) | 257 ms |
| `scene.apply`, 100,000 patches | 260 ms |
| `txn.undo` of those patches | 267 ms |
| `entity.patch` round trip, 101k entities | median 0.017 ms, p99 0.024 ms |
| `txn.begin`, 101k entities | 18.0 ms |
| recovery snapshot on the world thread, 100k entities | 1.5–1.7 ms |
| recovery write on its own thread (26 MiB) | 124 ms (70 ms on a quieter machine) |
| edit round trip for 6 s, recovery off / on | p99 0.146 / 0.158 ms, max 0.98 / 1.77 ms |
| restore at start, 100k entities | 203 ms |

Round trips are with simulation stopped.

## Tests

`ctest -R 'nexus|player'`. `tests/nexus/mcp_room_transcript.jsonl` is the recorded session of the real `aether mcp`
process. Fuzzing: `AETHER_FUZZ_SEED`, `AETHER_FUZZ_ITERATIONS`. No leak checking (no LeakSanitizer here).

## Known limits

- Journal and snapshots are in memory only. Recovery covers the authored scene, not a running simulation. It does
  not survive power loss better than the file system's own `fsync` does. An engine started by the bridge stays until
  killed.
- Memory: a scratch copy doubles the scene, each open transaction adds up to two forks. Not measured.
- No job IDs, progress, Luau, assets, capture or profiling. POSIX sockets; tested on macOS only.
- Acceptance 1 is covered without the image. Acceptance 6 has no Player target to inspect: a test only checks that
  the runtime modules do not depend on nexus.

## For the lead to confirm

- `scene::World::apply`, added for atomic commits, and the public nexus headers.
- `set` replaces a component (absent fields take defaults), `patch` merges; `create` makes missing ancestors and
  always adds `Transform`; a conflict closes the transaction; `sim.step` from stopped starts a paused run.
- `core` flattens nested `Error::got`, so nexus reattaches conflict values when it writes the response. An
  `Error` field for trusted structured details would remove that side channel.
