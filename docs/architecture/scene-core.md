# Scene core

Status: accepted by the lead on 2026-12-22, decisions below; independent review pending. Covers `engine/core`, `engine/platform` (files only)
and `engine/scene`.

## Build

`cmake --preset debug|release|asan|tsan`, then `cmake --build --preset <p>` and `ctest --preset <p>`, always under
`tools/heavy.sh`. Benchmark: `cmake --build --preset release --target bench`. Targets: `aether_core`,
`aether_platform` -> core, `aether_scene` -> core. EnTT and yyjson are linked privately.

## Public API (`#include "aether/<module>/..."`)

| Header | Contents |
|---|---|
| `core/error.h` | `Result<T>` = `std::expected<T, Errors>`; `Error{code,message,path,got,hint,retryable}`; `to_json` |
| `core/json_value.h`, `json.h` | `Json` owning value; `parse_json` with limits; `write_json` |
| `core/id.h` | `EntityId`, `e_%016x` form, `IdAllocator` |
| `core/log.h` | `Logger`: ring of structured records, `query`, sink |
| `core/jobs.h` | `JobSystem`: `submit`, `wait`, `parallel_for` |
| `core/math.h` | `Vec3`, `Quat`, `Mat4`, `compose` |
| `platform/files.h` | `read_file`, `write_file_atomic`, `resolve_within` |
| `scene/components.h` | component structs, `ComponentValue` variant, `ComponentType` |
| `scene/schema.h` | registry (type, unit, range, default, enum, doc), validate, JSON read/write, describe |
| `scene/world.h` | `World`, `EntityRecord`, `Snapshot` |
| `scene/diff.h`, `serialize.h` | `diff`, `save_scene`, `load_scene` |

## Invariants

- Every mutation is all or nothing. Success raises `revision` by one; failure changes nothing and uses no ID.
- IDs are never reused: the counter is saved as `next_id`, survives restore, and is shared by forked worlds.
  Only `revive` and `restore` bring an ID back, and then for the same entity.
- A path is the chain of `Name` components. Sibling names are unique. An unnamed ancestor means no path.
- The hierarchy is acyclic and at most 256 deep. `destroy` removes the subtree and returns records for `revive`.
- `set_parent` keeps the local transform.
- Versions: one per entity and component (removal counts), plus a structure version for creation and reparenting.
  A dead entity reports 0, so conflict checks must test `alive` too. `restore` touches only what differs.
- Component storage is only reachable as `const`; every write goes through validation.
- The schema is the only place ranges and field names are declared. Defaults are the struct initializers.
- Rotations are stored normalised. Degrees, sRGB and Euler forms are input only.

## Scene file, version 1

`{"format":"aether.scene","version":1,"next_id":"e_...","entities":[{"id","parent"?,"components":{...}}]}`.
Entities ascend by ID, one per line, all fields written, floats in shortest float form. Missing fields take defaults;
unknown keys, components, fields or versions are errors. There is no migration yet: add it with version 2.

## Measured

Command: `tools/heavy.sh ./build/release/tests/scene_bench` on 2026-12-22. Apple M4, macOS 26.6.1, Apple clang 21,
`-O3`, single thread, load average about 2. 100,000 entities (100 groups of 999 named mesh entities). Median of 5.

| Operation | ms |
|---|---|
| create (one call each) | 38 |
| query Transform + MeshRenderer | 0.6 |
| world transforms, all | 1.8 |
| 100,000 path lookups | 2.8 |
| save to string (records cached / not) | 81 / 89 |
| write file atomically / read it (27.6 MiB) | 5.7 / 2.8 |
| load from string | 150 |
| snapshot (nothing cached / 1% changed) | 9.9 / 0.8 |
| diff / restore, 1% changed | 0.3 / 4.1 |
| fork | 7.7 |
| destroy all, by group | 23 |

The reads are from the OS file cache, and `fsync` on macOS does not force the drive to flush.

## Known limits

- `World` is single-threaded, including `const` calls (`snapshot` fills a cache). `Snapshot` is safe to share.
- `get<T>` pointers die at the next mutation.
- Records are cached per entity after `snapshot` or save, so memory holds roughly a second copy (not measured).
  `snapshot` still walks and sorts every entity; only the record data is copy-on-write.
- Save and load build a `Json` tree per entity or per file. Load peak memory is not measured; a file near the
  512 MiB limit could exhaust memory, and allocation failure terminates the process.
- IDs issued after the last save are issued again if that older file is reloaded in a new session.
- Revisions and versions are not saved; a loaded world starts at revision 1.
- Components are a closed, compile-time list. Script or plugin components are not supported.
- World transforms are recomputed on each call. Extreme scales down a deep chain can overflow to infinity.
- `resolve_within` checks at call time only (no protection against a concurrent link swap). POSIX only.
- LeakSanitizer is not available with Apple clang on arm64, so `asan` did not check for leaks.

## Lead decisions, 2026-12-22

- The closed component list stays. Script and plugin data will use one built-in component holding named, schema-checked
  JSON values (Stage 5), so no storage redesign is needed.
- `World::set_parent` keeps the local transform. The command layer offers `keep: "local" | "world"`, default `local`.
- `MeshRenderer.material` names a material asset. When empty, the entity's own `Material` component is used, else the
  default material. Meshes with several materials need slots; this is decided with glTF import in Stage 2.
- Transactions may use `fork()` as their private overlay; its measured cost is 7.7 ms at 100,000 entities.
- Subtree destroy, unique sibling names, depth limit, shared ID allocator, unsaved revisions and field names: accepted.
