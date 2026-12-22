# ADR 0001: Initial dependencies

Status: accepted for Stage 1, 2026-12-22. Facts are in `docs/dependencies.md`. Nine versions and licenses were
re-checked against GitHub by the lead.

| Need | Choice | Note |
|---|---|---|
| Window, input | SDL3 3.4.22 | HIDAPI is used under its BSD option |
| ECS | EnTT 4.0.0 | hidden behind `scene`; handles never leave the engine |
| Physics, animation | Jolt 5.7.0, ozz 0.17.0 | Stage 5 |
| Scripting, audio | Luau 0.751, miniaudio 0.11.26 | Luau first used for `scene.script` |
| JSON | yyjson 0.13.0 | the only JSON library, in tools and Player |
| glTF | fastgltf 1.0.3 | import step only; simdjson and simdutf are Apache-2.0 or MIT |
| Mesh processing | meshoptimizer 1.3, MikkTSpace | import step |
| Tests | doctest 2.5.3 | |
| Formatting | `std::format` | avoids fmt; revisit if build time or size suffers |
| Logging | own small structured logger | log records are queryable data, so spdlog adds little |
| Profiling, overlay | Tracy 0.15.1, Dear ImGui 1.93.1 | development builds only |
| MCP | own stdio JSON-RPC bridge | no official C++ SDK exists |
| Texture compression | undecided | if KTX is used, `LIBKTX_FEATURE_ETC_UNPACK=OFF` |

Dependencies are fetched by CMake at pinned commits with hashes, and are added only when first used.
