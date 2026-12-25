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
| `core/jobs.h` | `JobSystem`: `submit`, `wait` (runs only the awaited job), `parallel_for` |
| `core/math.h` | `Vec3`, `Quat`, `Mat4`, `compose` |
| `platform/files.h` | `read_file`, `write_file_atomic`, `resolve_within` |
| `scene/components.h` | component structs, `ComponentValue` variant, `ComponentType` |
| `scene/schema.h` | registry (type, unit, range, default, enum, doc), validate, JSON read/write, describe |
| `scene/world.h` | `World`, `EntityRecord`, `Snapshot` |
| `scene/diff.h`, `serialize.h` | `diff`, `save_scene` (returns `Result`), `load_scene` |

## Invariants

- Every mutation is all or nothing. Success raises `revision` by one; failure changes nothing and uses no ID.
- IDs are never reused: the counter is saved as `next_id`, survives restore, and is shared by forked worlds.
  Only `revive` and `restore` bring an ID back, and then for the same entity.
- A path is the chain of `Name` components. Sibling names are unique. An unnamed ancestor means no path.
- At most `kMaxEntities` (1,048,576) entities live in a world; `set_entity_limit` lowers it. `create`, `revive`,
  `from_records`, load, `restore` and `apply` fail with `limit_exceeded` before changing anything.
- IDs are below `kMaxEntityId` and `next_id` never exceeds it, so what is saved loads. `save_scene` fails rather
  than exceed the load size limit.
- Allocation failure terminates: World mutators are `noexcept`, and a job that throws `bad_alloc` terminates too.
- ID hashing is seeded per process, so chosen IDs cannot be made to collide.
- Error texts are cut at 512 bytes and `got` is summarised.
- `wait` cannot deadlock on an acyclic graph; a chain of waits nests on one stack.
- The hierarchy is acyclic and at most 256 deep. `destroy` removes the subtree and returns records for `revive`.
- `set_parent` keeps the local transform.
- Versions: one per entity and component (removal counts), plus a structure version for creation and reparenting.
  A dead entity reports 0, so conflict checks must test `alive` too. `restore` touches only what differs.
  Versions and revisions count within one `World`: forks count independently and loads restart at 1, so numbers
  from two worlds cannot be compared. An overlay must check against the versions it recorded in the base world.
- Component storage is only reachable as `const`; every write goes through validation.
- The schema is the only place ranges and field names are declared. Defaults are the struct initializers.
- Rotations are stored normalised. Degrees, sRGB and Euler forms are input only.

## Scene file, version 4

`{"format":"aether.scene","version":4,"next_id":"e_...","entities":[{"id","parent"?,"components":{...}}]}`.
Entities ascend by ID, one per line, floats in shortest float form. Missing fields take defaults;
unknown keys, components, fields or versions are errors. Older versions are read and look as they did (`load_scene`), but for one wrong default: version 1
had another meaning of `SkyLight.nits` and cameras that always kept `exposure_ev100`; before version 3 the air of every
computed sky had a visual range of 54 km, so `SkyLight.visual_range` becomes that where the file has none, and a scene with a
sun but without a SkyLight gets one on the sun's entity. Before version 4 the default of `SkyLight.diffuse` was 0.75, which was a mistake
(`validation.md`). Every 0.75 in such a file becomes 1, today's default, and their shadows by day get brighter; any other value stays. From version 4 on a 0.75 is somebody's choice.
Saving writes the current version.

**Only the fields that differ from the component's default are written**, compared to the bit (-0 is not 0); a component of nothing but
defaults is `{}`, as its presence means something. So a scene follows a default that we change, and shows what somebody chose. This holds for
`scene.save` and the recovery file. What follows from it:

- A value that somebody set and that happens to be the default is not told apart from one that nobody set.
- Files from before 2026-12-25 hold every field, and so what the defaults were then. Saved again, they lose those that are today's defaults and
  keep the others, a `clouds` of 0.5 for one, which becomes `"cloud_cover":0.324`: only somebody who knows the scene can say whether that was meant.
- To change a default so that saved scenes look as they did, raise the version and fill in the old value on loading, as for version 3.
- Whoever reads a scene file without `load_scene` has to fill in the defaults (`describe`), or ask the engine: `scene.query` gives all fields.

Every field is written (`Fields::all`) where a value must not depend on the engine that reads it: in saved games, and with them in `sim.hash`,
and in every answer: queries, `snapshot.diff`, conflicts. An exported game has its scenes and its engine together, so its defaults stay.

No default is worked out from something else. Some stand for "as something else says" and are left out like any other: `Camera.night_darkness`
-1 (as the sky is), `SkyLight.nits` 0 (the sky that the sun makes), `Collider.mesh` "" (the MeshRenderer's). `Script.params` always held only
what differs from what the script declares.

## Measured

Command: `tools/heavy.sh ./build/release/tests/scene_bench` on 2026-12-22. Apple M4, macOS 26.6.1, Apple clang 21,
`-O3`, single thread. 100,000 entities (100 groups of 999 named mesh entities). "Before" is commit a67609b, built
and run alternately with "after" in one session (load average 4 to 7); middle of 3 runs, each a median of 5.

| Operation | before ms | after ms |
|---|---|---|
| create (one call each) | 38 | 41 |
| query Transform + MeshRenderer | 0.6 | 0.7 |
| world transforms, all | 1.8 | 2.3 |
| 100,000 path lookups | 2.6 | 2.6 |
| save to string (records cached / not) | 83 / 88 | 83 / 89 |
| write file atomically / read it (27.6 MiB) | 5.7 / 2.5 | 5.7 / 2.4 |
| load from string | 150 | 151 |
| snapshot (nothing cached / 1% changed) | 9.5 / 0.7 | 9.5 / 0.8 |
| diff / restore, 1% changed | 0.25 / 3.7 | 0.25 / 4.8 |
| fork | 7.6 | 7.0 |
| destroy all, by group | 22 | 23 |

The reads are from the OS file cache, and `fsync` on macOS does not force the drive to flush.

Without the defaults (2026-12-24, Apple M4, every field written against only what differs, by turns; `scene_bench FILE` takes a scene file):

| Scene | file | save | load |
|---|---|---|---|
| Cascades, 1,757 entities (15 rounds, each a median of 5) | 453,086 -> 319,545 bytes | 1.44 -> 1.15 ms | 2.56 -> 2.13 ms |
| the 100,000 entities above (one round) | 29.7 -> 19.4 MiB | 83 -> 73 ms | 170 -> 141 ms |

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
- `write_file_atomic` keeps permission bits but not owner, ACLs, extended attributes or hard links.
- One finite float (±7.038531e-26) reloads as its neighbour.
- Hashes of sibling names and JSON keys are not seeded.
- A component removed and then revived with its entity reports version 0 again.
- LeakSanitizer is not available with Apple clang on arm64, so `asan` did not check for leaks.

## Lead decisions, 2026-12-22

- The closed component list stays. Script and plugin data will use one built-in component holding named, schema-checked
  JSON values (Stage 5), so no storage redesign is needed.
- `World::set_parent` keeps the local transform. The command layer offers `keep: "local" | "world"`, default `local`.
- `MeshRenderer.material` names a material asset. When empty, the entity's own `Material` component is used, else the
  default material. Meshes with several materials need slots; this is decided with glTF import in Stage 2.
- Transactions may use `fork()` as their private overlay; its measured cost is 7.7 ms at 100,000 entities.
- Subtree destroy, unique sibling names, depth limit, shared ID allocator, unsaved revisions and field names: accepted.
