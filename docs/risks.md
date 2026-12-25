# Risk register

Reviewed at the end of each stage. L is likelihood, I is impact (1 low, 3 high).

| # | Risk | L | I | Early signal | Response |
|---|---|---|---|---|---|
| 1 | Radiance misses its GPU budget on the M4 | 2 | 3 | Stage 3 diffuse GI over 5.5 ms | Levers listed in `lumen-report.md` section 4, applied openly as named settings |
| 2 | Hash cache leaks or looks blocky | 2 | 3 | Sealed-room and mirror tests | Cards behind the same lookup |
| 3 | Quality falls short of Lumen in motion | 2 | 3 | Flicker, ghosting and light-switch tests | Temporal gradients; motion tests run from the first GI build |
| 4 | Foliage and overlapping geometry slow rays | 3 | 2 | Alpha-test spike; overlap scene | Opaque proxies, triangle budgets, asset warnings |
| 5 | 16 GB memory distorts builds and benchmarks | 3 | 2 | Swap use above 5 GB | One heavy job at a time; log swap with results; repeat runs |
| 6 | Hardware Lumen does not work on macOS | 2 | 2 | First Unreal session | Compare with software Lumen, labelled, plus the path tracer |
| 7 | Our path tracer is wrong, so every comparison is wrong | 1 | 3 | Furnace test or Cycles disagreement | Independent check before it judges anything |
| 8 | RHI lifetime or barrier bugs | 2 | 3 | Validation errors, flicker | Metal validation in every test run; independent review |
| 9 | DX12 design assumptions are wrong | 2 | 2 | No early signal without hardware | Labelled unvalidated; needs a Windows machine |
| 10 | Slang defect in a key kernel | 2 | 2 | GPU conformance tests | Native MSL wrapper; pinned version |
| 11 | Clean-room breach | 1 | 3 | Agent reads Unreal source | Rule in every brief; reports state sources read |
| 12 | Agents diverge or overwrite each other | 2 | 2 | Interface changes in review | Lead owns interfaces and commits; separate directories |
| 13 | Scope: the full specification outgrows the effort | 3 | 2 | Stages slipping | Stage gates; working engine at the end of each stage |
| 14 | A flaw in QuickJS lets a player's script out of its lock | 1 | 3 | A fix of that kind in quickjs-ng's releases | `docs/scripting/authors.md`: a process of its own before strangers can share scripts; until then for people who know each other, and all of them can be switched off |
