# Command API and MCP

Status: Stage 0 proposal. One registry serves C++, CLI, Preview and MCP. A capability that is not a registered command
does not exist.

## Command definition

Each command registers a name (`entity.create`), a version, input and output schemas, a kind (`query`, `mutation`,
`job`), a permission scope, and flags (`undoable`, `dry_run`, `dev_only`). CLI help, MCP schemas and validation are all
generated from this registration.

## Envelope

Request:
```json
{"id": 7, "cmd": "entity.set", "args": {}, "session": "s_lighting", "txn": "t_19", "dry_run": false}
```
Success:
```json
{"id": 7, "ok": true, "result": {}, "affected": ["e_00000000000004d2"], "revision": 881, "warnings": []}
```
Failure:
```json
{"id": 7, "ok": false, "error": {
  "code": "invalid_value", "message": "roughness must be between 0 and 1",
  "path": "ops[3].set.Material.roughness", "got": 1.7, "hint": "Use 1.0 for fully rough", "retryable": false}}
```
When there are several errors, `error` holds the first and also an `errors` array with all of them, capped at 100.
Codes: `unknown_command`, `invalid_value`, `not_found`, `ambiguous`, `conflict`, `permission_denied`, `limit_exceeded`,
`capability_missing`, `compile_failed`, `cancelled`, `timeout`, `device_lost`, `internal`.

## Identity

- Entity IDs are 64-bit, never reused, saved with the scene, and written as strings because JSON numbers lose
  precision above 2^53. EnTT handles never leave the engine.
- Every entity may have a unique path (`/village/inn/door`). Commands accept an ID or a path; results always give IDs.
- In a batch, `"as": "$door"` names a new entity so later operations can refer to it.

## Units and conventions

Metres, kilograms, seconds, radians in storage (degrees accepted as `{"deg": 45}`), right-handed, Y up, -Z forward as
in glTF. Color inputs are linear unless tagged `{"srgb": "#ffb070"}`. Lights use lux, lumens and nits.

## Batch

`scene.apply` is the main write path. It runs a list of operations as one transaction, so a whole scene takes one call.

```json
{"cmd": "scene.apply", "args": {"ops": [
  {"op": "create", "as": "$inn", "path": "/village/inn", "set": {"Transform": {"position": [0, 0, 0]}}},
  {"op": "create", "parent": "$inn", "path": "lantern",
   "set": {"PointLight": {"lumens": 800, "color": {"srgb": "#ffb070"}}}},
  {"op": "scatter", "prefab": "asset:pine", "area": {"center": [0, 0, 0], "radius": 80}, "count": 400, "seed": 7}
]}}
```

`scene.script` runs sandboxed Luau that emits the same operations. It has no file, network or clock access, uses a
seeded random source, and has instruction, memory and operation limits. Its output passes the same validation.

## Transactions and multiple agents

- `txn.begin` returns a private overlay on the current revision. Reads see the overlay; others do not.
- Versions are kept per entity and component. The transaction records what it read explicitly and what it wrote.
- `txn.commit` succeeds only if none of those versions changed. Otherwise it returns `conflict` listing entity,
  component, base, current and proposed values, and the session that changed it. Nothing is merged silently.
- Structural operations also check parents and referenced assets, so an agent cannot attach to a deleted entity.
- Every commit is journaled with session, label and inverse operations. Undo is a new commit and is conflict-checked too.
- Snapshots are named revisions using copy-on-write storage. `snapshot.diff` compares any two.
- Sessions carry scopes such as `scene.write:/village/**`, `asset.write`, `script.write`, `project.build`.
- Idle transactions expire. Losing a client rolls back its open transactions.

Session names give attribution between cooperating agents. They are not a security boundary against other programs
running as the same user.

## MCP

`aether mcp` is a small stdio bridge. It connects to the engine's per-user local socket (mode 0600), starts the engine if
needed, and reconnects after a restart, so the AI client's connection survives engine rebuilds. Tools stay few and broad;
detail is found through discovery.

| Tool | Purpose |
|---|---|
| `aether_status` | project, mode, revision, simulation state, errors, build info |
| `aether_describe` | list or detail commands, components, enums and limits |
| `aether_query` | find entities by component, name, tag, region, visibility or value; choose fields; paged |
| `aether_apply` | batch operations, with dry run |
| `aether_script` | sandboxed scene-building script |
| `aether_txn` | begin, commit, roll back, undo, history, snapshot, restore, diff |
| `aether_assets` | import, search, inspect, dependencies, unused |
| `aether_sim` | play, pause, step, reset, input injection, keep |
| `aether_capture` | images and buffers from any camera, with metadata |
| `aether_compare` | image metrics against a reference |
| `aether_profile` | CPU and GPU pass timings, memory, over N frames |
| `aether_project` | create, validate, build, test, package |
| `aether_command` | any registered command by name |

Captures return a downscaled image inline plus the path of the full file. Buffers include `final`, `hdr`, `depth`, `normal`,
`albedo`, `roughness`, `metallic`, `emissive`, `motion`, `direct`, `indirect`, `shadow` and `occlusion` (planned: `reflections`,
`surface_cache` and `probes`). `settings.mode` chooses `fast` or `radiance` for one capture,
`render.settings` for all that follow. In radiance mode, `settings.reflections` (default true) and `settings.fewer_rays` (default
false) control reflections; the `settings` of a result say what was used. The result names the mode and says in `indirect_light` what the picture lacks. Any buffer can
also return statistics (minimum, maximum, mean, NaN count), often better than an image for finding faults.

Long work returns a job ID with progress, cancellation and a final structured result.

## Default limits, configurable per project

| Limit | Default |
|---|---|
| Operations per batch | 100,000 |
| Request size | 32 MiB |
| Script time | 5 s |
| Query page | 200 entities |
| Files | project directory only, after symlinks are resolved |

## Stage 1 acceptance

1. An MCP client creates a lit scene in one call, queries it, captures it, and the image matches a stored reference.
2. A batch with one invalid operation changes nothing and reports the exact path of the error.
3. Two sessions editing the same component: the second commit returns `conflict`. Different components: both commit.
4. Killing and restarting the engine leaves the MCP bridge connected, and the next call succeeds.
5. Fuzzed requests never crash the engine, run under address and undefined-behavior sanitizers.
6. A test confirms that the Player binary contains no command server symbols.
