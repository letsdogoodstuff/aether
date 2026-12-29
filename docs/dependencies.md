# Third-party dependencies: audit

Audit date: 2026-12-22. Method and limits are in "Method" at the end. Rule 8 of `CLAUDE.md` applies: name, version, license and purpose are recorded here.

Terms used below:
- **Measured**: from `gh api` output run on 2026-12-22.
- **Sourced**: from a file in the official repository (URL given).
- **Unconfirmed**: not found by the checks above. Nothing is inferred. "Unconfirmed" for a platform means no CI or documentation evidence was found in the repository, not that the library fails there.
- "macOS arm64" uses the GitHub runner labels: `macos-latest` is "macOS 26 Arm64" and `macos-15` is "macOS 15 Arm64" (sourced: https://github.com/actions/runner-images/blob/main/README.md).

## Summary table

Placement: **Player** = shipped in the Player runtime. **Dev** = development, tools, or cook/bake only. "Player optional" means include only if the feature needs it.

| # | Library | Latest stable (date) | License (confirmed from file) | Last commit (default branch) | macOS arm64 | Windows | Emscripten | Build | Placement |
|---|---|---|---|---|---|---|---|---|---|
| 1 | SDL3 | release-3.4.22 (2026-12-01) | Zlib | 2026-12-22 | Yes | Yes | Yes | CMake | Player |
| 2 | Jolt Physics | v5.7.0 (2026-11-14) | MIT | 2026-12-22 | Yes | Yes | Yes | CMake | Player |
| 3 | EnTT | v4.0.0 (2026-07-23) | MIT | 2026-12-09 | Yes | Yes | Unconfirmed | CMake, single_include | Player |
| 4 | ozz-animation | 0.17.0 (2026-08-01) | MIT | 2026-08-01 | Yes | Yes | Yes | CMake | Player |
| 5 | Luau | 0.751 (2026-12-18) | MIT | 2026-12-18 | Yes | Yes | Yes | CMake | Player if scripting ships |
| 6 | miniaudio | 0.11.26 (2026-10-31) | Public domain OR MIT-0 (choice) | 2026-10-31 | Yes | Yes | Yes | CMake, single header | Player |
| 7 | Recast / Detour | v1.6.0 (2023-05-21) | Zlib | 2026-02-27 | Yes | Yes | Unconfirmed | CMake | Detour: Player. Recast: Dev |
| 8 | meshoptimizer | v1.3 (2026-09-25) | MIT | 2026-12-13 | Yes | Yes | Unconfirmed | CMake | Dev (cook). Player optional (decoder) |
| 9 | Dear ImGui | v1.93.1 (2026-11-26) | MIT | 2026-12-22 | Yes | Yes | Yes | Source files, no CMake | Dev |
| 10 | Tracy | v0.15.1 (2026-12-18) | BSD-3-Clause | 2026-12-21 | Yes | Yes | Yes | CMake | Dev |
| 11 | fastgltf | v1.0.3 (2026-12-20) | MIT | 2026-12-19 | Yes | Yes | Unconfirmed | CMake | Dev (cook). Player only if runtime glTF |
| 12 | cgltf | v1.15 (2025-02-09) | MIT | 2026-02-02 | Yes | Yes | Unconfirmed | Single header, no CMake | Dev (cook) |
| 13 | simdjson | v5.5.0 (2026-12-20) | Apache-2.0 OR MIT | 2026-12-22 | Yes | Yes (msys2 on windows-latest) | Yes | CMake | Dev |
| 14 | nlohmann/json | v3.12.0 (2025-04-11) | MIT | 2026-12-22 | Yes | Yes | Yes | CMake, single_include | Dev |
| 15 | yyjson | 0.13.0 (2026-09-08) | MIT | 2026-12-21 | Yes | Yes | Yes | CMake, src/yyjson.c/.h | Player (if runtime JSON) |
| 16 | stb | No release or tag (header reads v2.34) | Public domain OR MIT (choice) | 2026-12-11 | Unconfirmed | Unconfirmed | Unconfirmed | Single header per file, no CMake | Player (per file used) |
| 17 | doctest | v2.5.3 (2026-07-06) | MIT | 2026-03-27 | Yes | Yes | Unconfirmed | CMake, single header | Dev (test) |
| 18 | Catch2 | v3.16.1 (2026-10-08) | BSL-1.0 | 2026-12-21 | Yes | Yes | Unconfirmed | CMake, amalgamated extras | Dev (test) |
| 19 | Basis Universal | v2_50_final_snapshot (2026-12-22) | Apache-2.0 (+ bundled BSD zstd) | 2026-12-07 | Unconfirmed | Unconfirmed | Unconfirmed | CMake | Encoder: Dev. Transcoder: Player (see notes) |
| 20 | KTX-Software | v4.4.2 (2025-10-04). Prerelease v5.0.0-rc2 (2026-08-17) | Mixed. Repo files Apache-2.0. Bundled ETC decoder under Ericsson SLA. **Flagged** | 2026-12-17 | Yes | Yes | Yes | CMake | libktx: Player, after the ETC decision below. Tools: Dev |
| 21 | Slang | v2026.24.2 (2026-12-18) | Apache-2.0 WITH LLVM-exception (+ UIUC/NCSA file) | 2026-12-19 | Yes | Yes | Yes | CMake | Dev (shader bake) |
| 22 | spdlog | v1.17.0 (2026-01-04) | MIT | 2026-12-12 | Yes | Yes | Unconfirmed | CMake, header-only option | Dev |
| 23 | fmt | 12.2.1 (2026-11-07) | MIT | 2026-12-22 | Yes | Yes | Unconfirmed | CMake, header-only option | Player |
| 24 | mimalloc | v3.7.2 (2026-12-01) | MIT | 2026-12-01 | Yes | Yes | Yes | CMake | Player optional |
| 25 | MikkTSpace | No release or tag | Custom zlib-style notice, no SPDX. **Flagged** | 2020-03-25 | Unconfirmed | Unconfirmed | Unconfirmed | C files, no build file | Dev (cook) |
| 26 | MCP C++ SDK | **None official found** | n/a | n/a | n/a | n/a | n/a | n/a | Dev (MCP server) |
| 27 | godot-cpp | Used: godot-4.5-stable (commit e83fd090) | MIT | n/a | Yes | n/a | n/a | CMake | Only in the Godot add-on `integrations/godot`: the C++ bindings of Godot's extension interface, linked statically. Not in the engine or the Player. Added 2026-12-26 |

## Concerns (action needed)

1. **KTX-Software compiles a non-open-source decoder by default.** `external/etcdec/etcdec.cxx` is under an Ericsson license, not open source (sourced: https://github.com/KhronosGroup/KTX-Software/blob/HEAD/LICENSE.md). `lib/CMakeLists.txt` line 95 sets `LIBKTX_FEATURE_ETC_UNPACK` to `ON` by default and adds that file at line 216 (sourced: https://github.com/KhronosGroup/KTX-Software/blob/HEAD/lib/CMakeLists.txt). Decision needed before shipping: set it to `OFF`, or accept the Ericsson license terms (`LICENSES/LicenseRef-ETCSLA.txt`).
2. **SDL bundles HIDAPI, which is offered under GPL-3.0 as one of three licenses.** Files: `src/hidapi/LICENSE-gpl3.txt`, `LICENSE-bsd.txt`, `LICENSE-orig.txt` (sourced: https://github.com/libsdl-org/SDL/blob/HEAD/src/hidapi/LICENSE.txt). The choice is made by the user. Confirm which option SDL's build uses. Do not ship a GPL build by accident.
3. **fastgltf downloads simdjson and simdutf by default.** `FASTGLTF_DOWNLOAD_SIMDJSON` is `ON` and simdutf is linked (sourced: https://github.com/spnda/fastgltf/blob/HEAD/CMakeLists.txt). Their licenses are unconfirmed in this audit. Check them if fastgltf is adopted.
4. **Basis Universal's latest "release" is a snapshot dated today.** Tag `v2_50_final_snapshot` is named "final snapshot of v2.5 before v3.0" and was published 2026-12-22 (measured). Its only CI is `static_checks.yml` on ubuntu-24.04, so macOS, Windows and Emscripten are unconfirmed.
5. **Recast/Detour's latest release is from 2023.** v1.6.0 is from 2023-05-21 (measured). Commits continue to 2026-02-27. Pin a commit.
6. **MikkTSpace has no SPDX license and no release.** The notice is a zlib-style text in `mikktspace.h` and `mikktspace.c` (sourced: https://github.com/mmikk/MikkTSpace). The repository license field is `null` (measured). Its last commit is 2020-03-25 (measured). It is permissive in substance but needs a legal read before shipping.
7. **No official MCP C++ SDK exists.** The `modelcontextprotocol` organization lists TypeScript, Python, Kotlin, Java, Swift, Rust, Ruby, C#, Go and PHP SDKs. No C++ repository is in the list (measured: `gh api orgs/modelcontextprotocol/repos`). A repository search for a C++ MCP SDK found no official one. The MCP server is development-only, so this is a build-choice issue, not a shipping issue.
8. **Keep Dear ImGui, Tracy and the test frameworks out of the Player.** Each is listed as Dev above.

## Alternatives side by side

### glTF import (fastgltf vs cgltf)

| | fastgltf | cgltf |
|---|---|---|
| License | MIT (sourced: https://github.com/spnda/fastgltf/blob/HEAD/LICENSE.md) | MIT (sourced: https://github.com/jkuhlmann/cgltf/blob/HEAD/LICENSE) |
| Latest | v1.0.3 (2026-12-20) | v1.15 (2025-02-09) |
| Last commit | 2026-12-19 | 2026-02-02 |
| Language | C++ | C |
| Build | CMake, C++ modules CI (sourced: `modules.yml`) | Single header `cgltf.h`, no CMake file in tree |
| CI platforms | macOS (`macos.yml`: macos-15, macos-26), Windows (`x64.yml`: windows-latest; `arm.yml`: windows-11-arm) | macOS, Windows, Ubuntu via `build.yml` `*-latest` matrix |
| Emscripten | Unconfirmed | Unconfirmed |
| Extra dependencies | simdjson, simdutf (downloaded by default) | None |

**Suggestion: fastgltf**, for the cook step. It is C++ with CMake, has CI on macOS and Windows, and fits the C++23 rules. Accept its default dependency downloads, or turn them off and vendor them after review.

### JSON (yyjson vs nlohmann/json vs simdjson)

| | yyjson | nlohmann/json | simdjson |
|---|---|---|---|
| License | MIT | MIT | Apache-2.0 OR MIT |
| Latest | 0.13.0 (2026-09-08) | v3.12.0 (2025-04-11) | v5.5.0 (2026-12-20) |
| Last commit | 2026-12-21 | 2026-12-22 | 2026-12-22 |
| Read / write | Both | Both | Read (parse) only |
| Build | CMake, `src/yyjson.c/.h` | CMake, `single_include/nlohmann/json.hpp` | CMake |
| CI | macOS, Windows, Emscripten (`compilers.yml`) | macOS arm64, Windows, Emscripten (`ubuntu.yml`) | macOS, Windows (msys2), Emscripten |

**Suggestion: yyjson** for the Player, because it reads and writes JSON, is MIT, and has CI on all three platforms. Use nlohmann/json for dev tooling and MCP payloads, where its API is the priority. simdjson is not needed unless parsing becomes a measured bottleneck (no measurement exists yet).

### Test framework (doctest vs Catch2)

| | doctest | Catch2 |
|---|---|---|
| License | MIT (sourced: https://github.com/doctest/doctest/blob/HEAD/LICENSE.txt) | BSL-1.0 (sourced: https://github.com/catchorg/Catch2/blob/HEAD/LICENSE.txt) |
| Latest | v2.5.3 (2026-07-06) | v3.16.1 (2026-10-08) |
| Last commit | 2026-03-27 | 2026-12-21 |
| Build | CMake; `doctest/doctest.h` single header | CMake; `extras/catch_amalgamated.hpp/.cpp` |
| CI | macOS arm64 (`mac.yml`: macos-14, macos-15), Windows (`windows.yml`: windows-2025) | macOS (`mac-builds.yml`: macos-15), Windows (`windows-simple-builds.yml`) |
| Emscripten | Unconfirmed | Unconfirmed |

**Suggestion: doctest.** Its single header gives one file and no build step, and both are MIT-class. Catch2 is also fine if its BSL-1.0 terms are acceptable to the project.

### Logging and formatting (fmt vs spdlog)

| | fmt | spdlog |
|---|---|---|
| License | MIT (sourced: https://github.com/fmtlib/fmt/blob/HEAD/LICENSE) | MIT (sourced: https://github.com/gabime/spdlog/blob/HEAD/LICENSE) |
| Latest | 12.2.1 (2026-11-07) | v1.17.0 (2026-01-04) |
| Last commit | 2026-12-22 | 2026-12-12 |
| Header-only | Yes, `FMT_HEADER_ONLY` (sourced: fmt README) | Yes, header-only version (sourced: spdlog README) |
| Depends on | Nothing | fmt |
| CI | macOS (`macos.yml`: macos-15), Windows (`windows.yml`: windows-latest) | macOS (`macos.yml`: macOS-latest), Windows (`windows.yml`: windows-2022) |
| Emscripten | Unconfirmed | Unconfirmed |

**Suggestion: fmt for the Player and dev builds, with spdlog only for dev tooling**, because spdlog adds sinks and a logger runtime that the Player does not need, and it depends on fmt anyway.

## Per-library details

Each entry gives the official URL, the license file read, attribution duties for a shipped game, platform evidence (CI workflow files, sourced from the repository at HEAD), build integration, and placement.

### 1. SDL3
- URL: https://github.com/libsdl-org/SDL. Latest: release-3.4.22, 2026-12-01 (measured). Last commit 2026-12-22.
- License: Zlib. The root `LICENSE.txt` begins "Copyright (C) 1997-2026 Sam Lantinga" with zlib terms (sourced and read).
- Attribution: keep the copyright notice in source and documentation. Zlib has no binary notice clause.
- Bundled, mixed: `src/hidapi/` (BSD, GPL-3.0, or original HIDAPI license; see Concern 2). `src/video/yuv2rgb/LICENSE` is "Copyright (c) 2016, Adrien Descamps", BSD-style. The full text was not read (unconfirmed beyond the header).
- Platforms: macOS `release.yml` macos-latest and arm64 (`macos-arm64`); Windows `release.yml` windows-2025; Emscripten `generic.yml` emsdk.
- Build: CMake (`CMakeLists.txt`).
- Placement: **Player** (windowing, input, audio hooks).

### 2. Jolt Physics
- URL: https://github.com/jrouwe/JoltPhysics. Latest: v5.7.0, 2026-11-14 (measured). Last commit 2026-12-22.
- License: MIT. `LICENSE`: "Copyright 2021 Jorrit Rouwe" (read).
- Attribution: include the MIT copyright and permission notice in the game's credits or license file.
- Not for shipping: `Assets/LICENSE` and `Assets/Racetracks/LICENSE.txt` cover assets. `TestFramework/External/` (for example `Perlin.cpp`) is third-party test code. Exclude both from the Player (licenses not read).
- Platforms: macOS `build.yml` macos-latest and arm64 (`determinism_check.yml`: ubuntu-26.04-arm); Windows `build.yml` windows-2025-vs2026; Emscripten `build.yml` EMSCRIPTEN.
- Build: CMake. Placement: **Player**.

### 3. EnTT
- URL: https://github.com/skypjack/entt. Latest: v4.0.0, 2026-07-23 (measured). Last commit 2026-12-09.
- License: MIT. `LICENSE`: "Copyright (c) 2017-2026 Michele Caini" (read).
- Attribution: MIT notice.
- Platforms: macOS `build.yml` macOS-latest; Windows `build.yml` windows-latest; Emscripten unconfirmed.
- Build: CMake and `single_include/entt/entt.hpp`. Placement: **Player**.

### 4. ozz-animation
- URL: https://github.com/guillaumeblanc/ozz-animation. Latest: 0.17.0, 2026-08-01 (measured). Last commit 2026-08-01.
- License: MIT. `LICENSE.md` says "distributed under the MIT License (MIT)", "Copyright (c) 2020 Guillaume Blanc" (read). The API reports `NOASSERTION` because the file is not in GitHub's template format.
- Bundled, not for shipping: `extern/glfw` (zlib), `extern/gtest` (BSD), `extern/jsoncpp`. Used by samples and tests, not by the runtime library (unconfirmed for the runtime build).
- Platforms: macOS `macos.yml` macos-latest; Windows `windows.yml` windows-latest; Emscripten `wasm.yml` emsdk.
- Build: CMake. Placement: **Player**.

### 5. Luau
- URL: https://github.com/luau-lang/luau. Latest: 0.751, 2026-12-18 (measured). Last commit 2026-12-18.
- License: MIT. `LICENSE.txt` "Copyright (c) 2019-2026 Roblox Corporation" and "Copyright (c) 1994–2019 Lua.org, PUC-Rio" (read).
- Attribution: keep both copyright lines.
- Bundled, not for shipping: `extern/isocline`, `extern/rapidcheck` and `bench/other/boatbomber-HashLib` each have their own LICENSE file. Their terms were not read (unconfirmed).
- Platforms: macOS `build.yml` macos-latest and macos-15 arm (`macos-arm`); Windows `release.yml` windows-latest; Emscripten `build.yml` emsdk.
- Build: CMake. Placement: **Player** if scripting ships.

### 6. miniaudio
- URL: https://github.com/mackron/miniaudio. Latest: 0.11.26, 2026-10-31 (measured). Last commit 2026-10-31.
- License: a choice of Alternative 1 (public domain, Unlicense) and Alternative 2 (MIT No Attribution, MIT-0), per `LICENSE` (read). The user picks one. Neither needs attribution in a shipped game.
- Platforms: macOS `ci.yml` macos-latest and arm64; Windows `ci.yml` windows-latest; Emscripten `ci.yml` emsdk.
- Build: CMake and single header `miniaudio.h`. Placement: **Player**.

### 7. Recast / Detour
- URL: https://github.com/recastnavigation/recastnavigation. Latest release: v1.6.0, 2023-05-21 (measured). Last commit 2026-02-27.
- License: Zlib. `License.txt` "Copyright (c) 2009 Mikko Mononen" with zlib terms (read).
- Bundled, not for shipping: `RecastDemo/Contrib/imgui` (MIT) and `implot` (own LICENSE). These are demo-only.
- Platforms: macOS `Tests.yaml` macos-latest; Windows `Tests.yaml` windows-2022; Emscripten unconfirmed.
- Build: CMake. Placement: **Detour** in the Player (navigation queries). **Recast** in Dev (navmesh cook).

### 8. meshoptimizer
- URL: https://github.com/zeux/meshoptimizer. Latest: v1.3, 2026-09-25 (measured). Last commit 2026-12-13.
- License: MIT. `LICENSE.md` "Copyright (c) 2016-2026 Arseny Kapoulkine" (read).
- Platforms: macOS `build.yml` macos-latest and ARM64 runner; Windows `build.yml` windows-latest; Emscripten unconfirmed. The repository has a `js/` folder with WebAssembly files, but no Emscripten build step was found in CI.
- Build: CMake. Placement: **Dev** for cook. **Player** only if runtime decoding is needed.

### 9. Dear ImGui
- URL: https://github.com/ocornut/imgui. Latest: v1.93.1, 2026-11-26 (measured; a `-docking` tag also exists). Last commit 2026-12-22.
- License: MIT. `LICENSE.txt` "Copyright (c) 2014-2026 Omar Cornut" (read).
- Bundled, not for shipping: `examples/libs/glfw/COPYING.txt` (zlib). Examples only.
- Platforms: macOS `build.yml` macos-latest and macos-26; Windows `build.yml` job Build-Windows, windows-2025; Emscripten `build.yml` emsdk.
- Build: no CMake; compile the `imgui*.cpp` source files directly. Single header: no. Placement: **Dev only**.

### 10. Tracy
- URL: https://github.com/wolfpld/tracy. Latest: v0.15.1, 2026-12-18 (measured). Last commit 2026-12-21.
- License: BSD-3-Clause. `LICENSE` "3-clause BSD license. Copyright (c) 2017-2026, Bartosz Taudul" (read).
- Attribution: include the copyright notice and the BSD clause text. Do not use the author's name to endorse a product.
- Bundled: `public/libbacktrace` (BSD, own LICENSE file). Other files under `public/` were not checked (unconfirmed).
- Platforms: macOS `macos.yml` macos-latest; Windows `windows.yml` windows-latest and windows-arm64; Emscripten `emscripten.yml` emsdk.
- Build: CMake. Placement: **Dev only**. Build it into the Player only behind an explicit opt-in.

### 11. fastgltf
- URL: https://github.com/spnda/fastgltf. Latest: v1.0.3, 2026-12-20 (measured). Last commit 2026-12-19.
- License: MIT. `LICENSE.md` "Copyright (c) 2022 - 2026 Sean Apeler" (read).
- Platforms: macOS `macos.yml` macos-15 and macos-26 (macos-15 is arm64 per runner-images); Windows `x64.yml` windows-latest and `arm.yml` windows-11-arm; Emscripten unconfirmed.
- Build: CMake (`CMakeLists.txt`), plus C++ modules CI (`modules.yml`). Downloads simdjson by default (Concern 3).
- Placement: **Dev** (cook). **Player** only if glTF loads at runtime.

### 12. cgltf
- URL: https://github.com/jkuhlmann/cgltf. Latest: v1.15, 2025-02-09 (measured). Last commit 2026-02-02.
- License: MIT. `LICENSE` "Copyright (c) 2018-2021 Johannes Kuhlmann" (read). Note that the year range ends in 2021.
- Platforms: `build.yml` runs a matrix of windows, ubuntu and macos on `*-latest` runners, which includes macOS arm64 (macos-latest) and Windows (windows-latest). Emscripten unconfirmed.
- Build: single header `cgltf.h` and `cgltf_write.h`, no CMake file. Placement: **Dev** (cook).

### 13. simdjson
- URL: https://github.com/simdjson/simdjson. Latest: v5.5.0, 2026-12-20 (measured). Last commit 2026-12-22.
- License: Apache-2.0 (`LICENSE`) and MIT (`LICENSE-MIT`). The dual license is shown by the file names. Confirm which the project takes.
- Attribution if Apache-2.0: ship the Apache-2.0 license text with the game. No NOTICE file was found in the repository.
- Platforms: macOS `macos.yml` macos-latest; Windows via `msys2.yml` (windows-latest); Emscripten `emscripten.yml` emsdk.
- Build: CMake. Single header: unconfirmed. Placement: **Dev**.

### 14. nlohmann/json
- URL: https://github.com/nlohmann/json. Latest: v3.12.0, 2025-04-11 (measured). Last commit 2026-12-22.
- License: MIT. `LICENSE.MIT` "Copyright (c) 2013-2026 Niels Lohmann" (read).
- Platforms: macOS `macos.yml` macos-15 arm64 and macos-latest; Windows `windows.yml` windows-2025; Emscripten `ubuntu.yml` (contains EMSCRIPTEN).
- Build: CMake and `single_include/nlohmann/json.hpp`. Placement: **Dev**.

### 15. yyjson
- URL: https://github.com/ibireme/yyjson. Latest: 0.13.0, 2026-09-08 (measured). Last commit 2026-12-21.
- License: MIT. `LICENSE` "Copyright (c) 2020 YaoYuan" (read).
- Platforms: macOS `compilers.yml` macos-latest and `archs.yml` arm64; Windows `compilers.yml` windows-latest; Emscripten `compilers.yml` emsdk.
- Build: CMake, `src/yyjson.c` and `src/yyjson.h`. Placement: **Player** if JSON is needed at runtime.

### 16. stb
- URL: https://github.com/nothings/stb. No GitHub release and no tag (measured). `stb_image.h` header reads "stb_image - v2.34" (measured). Last commit 2026-12-11.
- License: public domain, or MIT (the file says "choose whichever you prefer"). `LICENSE` read.
- Attribution: none needed if taking the public domain option. Keep the MIT text if taking MIT.
- Bundled: `data/herringbone/license.txt` covers data, not code (unconfirmed).
- Platforms: only `ci-fuzz.yml` on ubuntu-latest exists. macOS arm64, Windows and Emscripten are unconfirmed.
- Build: one header per library, no CMake. Placement: **Player**, per file used (for example `stb_image.h`, `stb_truetype.h`, `stb_rect_pack.h`). Pin a file hash, since there is no version tag.

### 17. doctest
- URL: https://github.com/doctest/doctest. Latest: v2.5.3, 2026-07-06 (measured). Last commit 2026-03-27.
- License: MIT. `LICENSE.txt` "Copyright (c) 2016-2023 Viktor Kirilov" (read).
- Platforms: macOS `mac.yml` macos-14 and macos-15 arm64; Windows `windows.yml` windows-2025; Emscripten unconfirmed.
- Build: CMake and `doctest/doctest.h`. Placement: **Dev (test only)**.

### 18. Catch2
- URL: https://github.com/catchorg/Catch2. Latest: v3.16.1, 2026-10-08 (measured). Last commit 2026-12-21.
- License: BSL-1.0 (`LICENSE.txt` read: "Boost Software License - Version 1.0 - August 17th, 2003").
- Attribution: the Boost license requires the notice in source distributions; binaries need no notice.
- Platforms: macOS `mac-builds.yml` macos-15 (arm64); Windows `windows-simple-builds.yml` windows-2022 and windows-2025; Emscripten unconfirmed.
- Build: CMake and `extras/catch_amalgamated.hpp/.cpp`. Placement: **Dev (test only)**.

### 19. Basis Universal
- URL: https://github.com/BinomialLLC/basis_universal. Latest GitHub release: `v2_50_final_snapshot`, published 2026-12-22, named "final snapshot of v2.5 before v3.0" (measured). Last commit 2026-12-07.
- License: Apache-2.0 (`LICENSE` read). `NOTICE` (read) says redistributions and derivative works must carry the attribution notices from NOTICE (Apache §4(d)).
- Bundled, mixed: `zstd/LICENSE` is BSD (read). `OpenCL/license.txt`, `test_files/license.txt` and `webgl/*/assets/license.txt` cover test material and assets (not read).
- Platforms: only `static_checks.yml` on ubuntu-24.04. macOS arm64, Windows and Emscripten are unconfirmed, though the tree has `webgl/` examples.
- Build: CMake. Placement: **Dev** for the encoder. **Player** for the transcoder. The transcoder source was found at `contrib/previewers/lib/basisu_transcoder.cpp` and `contrib/single_file_transcoder/`. Its canonical location is unconfirmed.

### 20. KTX-Software
- URL: https://github.com/KhronosGroup/KTX-Software. Latest stable: v4.4.2, 2025-10-04 (measured). Prerelease v5.0.0-rc2, 2026-08-17 (measured, prerelease flag true). Last commit 2026-12-17.
- License: mixed (`LICENSE.md` read). Files unique to the repository are Apache-2.0. Many other licenses are in `LICENSES/`, including Ericsson ETC SLA (`LicenseRef-ETCSLA.txt`), Kodak, HI-Trademark and fmt. The file says the licenses are believed to be "mutually compatible", but this is the project's claim, not a verified one.
- Bundled: `external/astc-encoder`, `external/basis_universal` (Apache-2.0 with NOTICE), `external/dfdutils`, `external/fmt` (MIT), `external/etcdec/etcdec.cxx` (Ericsson, Concern 1).
- Platforms: macOS `macos.yml` arm64 and macos-latest; Windows `windows.yml` windows-latest and windows-11 (arm64 listed); Emscripten `web.yml` emsdk.
- Build: CMake. Placement: **libktx** in the Player, after Concern 1 is decided. **Tools** (`toktx`, `ktx`) in Dev.

### 21. Slang
- URL: https://github.com/shader-slang/slang. Latest: v2026.24.2, 2026-12-18 (measured). Last commit 2026-12-19.
- License: Apache-2.0 WITH LLVM-exception (`LICENSE` read). `LICENSES/LicenseRef-UOI-NCSA.txt` covers some files (permissive, not read in full).
- Attribution: Apache-2.0 notices if the compiler ships. It should not ship in the Player.
- Platforms: macOS `ci.yml` macos-latest and arm64; Windows `ci.yml` windows-latest; Emscripten `ci-slang-wasm.yml` and `ci.yml`.
- Build: CMake. Placement: **Dev** (shader compile at bake time). Player ships compiled shaders.

### 22. spdlog
- URL: https://github.com/gabime/spdlog. Latest: v1.17.0, 2026-01-04 (measured). Last commit 2026-12-12.
- License: MIT. `LICENSE` "Copyright (c) 2016 - present, Gabi Melman and spdlog contributors" (read).
- Platforms: macOS `macos.yml` macOS-latest; Windows `windows.yml` windows-2022; Emscripten unconfirmed.
- Build: CMake; header-only option. Placement: **Dev**.

### 23. fmt
- URL: https://github.com/fmtlib/fmt. Latest: 12.2.1, 2026-11-07 (measured). Last commit 2026-12-22.
- License: MIT. `LICENSE` "Copyright (c) 2012 - present, Victor Zverovich and {fmt} contributors" (read). `doc/LICENSE-exception` exists. Its scope was not checked (unconfirmed).
- Platforms: macOS `macos.yml` macos-15 arm64; Windows `windows.yml` windows-latest; Emscripten unconfirmed.
- Build: CMake; `FMT_HEADER_ONLY` option. Placement: **Player** and **Dev**.

### 24. mimalloc
- URL: https://github.com/microsoft/mimalloc. Latest: v3.7.2, 2026-12-01 (measured). Last commit 2026-12-01.
- License: MIT. `LICENSE` "Copyright (c) 2018-2025 Microsoft Corporation, Daan Leijen" (read).
- Platforms: macOS `test.yaml` macos-latest and macos-15 arm64; Windows `test.yaml` windows-latest; Emscripten `test.yaml` EMSCRIPTEN.
- Build: CMake and `include/mimalloc.h`. Placement: **Player** (optional allocator).

### 25. MikkTSpace
- URL: https://github.com/mmikk/MikkTSpace (official author repository; the README links to http://www.mikktspace.com/). No release, no tag (measured). Last commit 2020-03-25 (measured). The repository was last pushed 2024-07-20 (measured).
- License: custom notice in `mikktspace.h` and `mikktspace.c`, "Copyright (C) 2011 by Morten S. Mikkelsen". The notice allows use, alteration and redistribution with three conditions: no misrepresentation of origin, altered versions marked, and the notice kept. No SPDX (repository license `null`, measured). Needs a legal read.
- Build: plain C source and header, no build file. Platforms: unconfirmed (no CI). Placement: **Dev** (tangents at cook). Player only if tangents are generated at runtime.

### 26. MCP C++ SDK
- No official C++ SDK found. `gh api orgs/modelcontextprotocol/repos` lists about 50 repositories, none for C++ (measured, 2026-12-22). Official SDKs present: TypeScript, Python, Kotlin, Java, Swift, Rust, Ruby, C#, Go, PHP.
- The Aether MCP server is development-only. Options are to implement the protocol on top of a JSON library (nlohmann/json is a candidate) or to use a non-official C++ implementation after review. Neither option is confirmed here.

## Method

Commands run on 2026-12-22 (all repository data is from the GitHub REST API via `gh`):

- Repository metadata: `gh api repos/OWNER/REPO` (fields `license.spdx_id`, `pushed_at`, `archived`).
- Latest release: `gh api repos/OWNER/REPO/releases/latest` (fields `tag_name`, `published_at`). Tags: `gh api repos/OWNER/REPO/tags`. Releases and tags were both checked; Basis Universal and KTX-Software needed the prerelease and snapshot check described above.
- License text: `gh api repos/OWNER/REPO/license` (base64 decoded), and `gh api repos/OWNER/REPO/contents/PATH` for other license files.
- Last commit: `gh api "repos/OWNER/REPO/commits?per_page=1"` (`commit.committer.date`).
- Build and bundled files: `gh api "repos/OWNER/REPO/git/trees/HEAD?recursive=1"`, filtered for CMakeLists, single-header files, and license-like filenames.
- Platform evidence: CI workflow files fetched by `gh api repos/OWNER/REPO/contents/.github/workflows/FILE`, searched for `emsdk`, `emscripten`, `macos-*`, `windows-*`, `arm64`.
- Runner labels: `gh api repos/actions/runner-images/contents/README.md`.

Limits:
- Platform evidence is CI configuration, not test results. A "Yes" means the project's own CI builds on that platform.
- The `NOASSERTION` SPDX value for ozz-animation, miniaudio, Tracy, stb, KTX-Software, Slang and spdlog was resolved by reading the license files. The API value is not used.
- Transitive dependencies (for example simdutf, or the dependencies of Luau's `extern/`) were not audited beyond what is listed.
- Hardware tests and performance measurements: none run. Nothing here claims a runtime benchmark.
- Versions and dates are as the GitHub API reports them on 2026-12-22.

Sources: each repository's official URL (listed per entry) and GitHub API output on the date above.

## In use by the build

Pinned in `cmake/dependencies.cmake`, for the import step in `engine/assets/dependencies.cmake`, and for scripts and
navigation in the `dependencies.cmake` of their modules (archive of the
commit or release file, checked by SHA-256). Licenses as audited above.

| Library | Version | Commit | License | Purpose |
|---|---|---|---|---|
| EnTT | 4.0.0 | `85c6bba01404` | MIT | entity storage inside `scene` |
| yyjson | 0.13.0 | `6447536015f3` | MIT | JSON parse and write inside `core` |
| doctest | 2.5.3 | `2d0a9359a60c` | MIT | tests only |
| Recast Navigation (Recast, Detour, three files of DetourCrowd) | 1.6.0 | `6dc1667f5803` | Zlib | walkable mesh, paths and steering inside `navigation` |
| Slang | 2026.24.2 | release archive | Apache-2.0 WITH LLVM-exception | shader compiler; development and build only, never in the Player. On Windows `slang-compiler.dll` lies beside the programs |
| DirectX Shader Compiler (`dxcompiler.dll`, `dxil.dll`) | 1.10.2611 | release archive `dxc_2026_11_26.zip`, SHA-256 `c3a3a2ae487b` | University of Illinois/NCSA (`LICENSE-LLVM.txt`) for the compiler, Microsoft's terms (`LICENSE-MS.txt`) for `dxil.dll` | Windows only: makes and signs DXIL of the HLSL that Slang writes; development and build only, never in the Player |
| DirectX 12 Agility SDK (`Microsoft.Direct3D.D3D12`) | 1.621.0 | NuGet package, SHA-256 `560fb6b19048` | Microsoft's terms (`LICENSE.txt`), headers MIT (`LICENSE-CODE.txt`) | Windows only: headers, and the D3D12 runtime `D3D12/D3D12Core.dll`, which the Player has to bring along; `d3d12SDKLayers.dll` for development only |
| Microsoft Visual C++ runtime (`msvcp140.dll`, `msvcp140_2.dll`, `msvcp140_atomic_wait.dll`, `vcruntime140.dll`, `vcruntime140_1.dll`) | 14.52.37029.0, as Visual Studio 2026 has it | `VC\Redist\MSVC` of Visual Studio | Microsoft's terms of Visual Studio, whose [list of distributable code](https://aka.ms/vs/18/redistribution) has the folder | Windows only: the export puts them beside the game, unchanged |
| zlib | 1.4 | `99623ef70973` | Zlib | Windows only, as macOS has it: PNG and EXR files of captures, inside `render`'s `aether_capture`; not in the Player |
| fastgltf | 1.0.3 | `9a4233aec7d4` | MIT | glTF JSON parsing inside `assets` |
| simdjson | 5.3.0 | release files | Apache-2.0 OR MIT | required by fastgltf |
| simdutf | 9.3.3 | release files | Apache-2.0 OR MIT | required by fastgltf (base64 only) |
| meshoptimizer | 1.3 | `9e1f07b159d3` | MIT | dedup, ordering and LODs inside `assets` |
| MikkTSpace | none | `3e895b49d05e` | zlib-style notice | tangents; built from an altered copy (two UB fixes, large-buffer allocator) |
| stb_image, stb_image_write | 2.34 | `21866938dc82` | public domain or MIT | PNG and JPEG decode; write in tests only |
| bc7enc_rdo (bc7enc, rgbcx, bc7decomp) | none | `b9438627eef7` | MIT or public domain | BC7 and BC5 encoding and decoding inside `assets` |
| zlib | 1.2.12 | part of macOS, not bundled | Zlib | PNG and EXR compression of captures in `render`; the render tests read them with it |
| Compression (libcompression), CommonCrypto | with the system | part of macOS, not bundled | Apple's, as the system | packs and checks the pipelines that an export makes ready, in `rhi` (Metal only) |
| SDL3 | 3.4.22 | `4efb4a0d95e8` | Zlib; its `src/video/yuv2rgb` is BSD-3-Clause and linked in | windows, input and displays in `window`. HIDAPI (GPL-3, BSD or its original licence) is switched off and not built, so no choice among them is needed |
| Jolt Physics | 5.7.0 | `cf16769bb0ed` | MIT | rigid bodies, collision and the character in `physics`; CPU only, its GPU compute backends are not switched on |
| ozz-animation | 0.17.0 | `744eb9d99f60` | MIT | samples and blends clips of joints in `animation`, on the CPU; only its runtime and the builders of clips and skeletons are built, not its importers, tools, samples or bundled libraries. On x64 with its exact maths (`OZZ_BUILD_SIMD_REF`) instead of the processor's estimates, so that poses are the same as on ARM, bit for bit |
| quickjs-ng | 0.18.0 | `d7215b0ad3fc` | MIT | runs game scripts in `script`; its file and process library (quickjs-libc) is not built. Patched (`engine/script/quickjs-limits.patch`, ours, MIT like QuickJS): the interrupt handler is asked every 100 steps instead of 10,000, and also inside the loops of the built-ins (sorting, searching, JSON, reading regular expressions, comparing long texts and the like) and of the compiler, and big integers are held to 16 Kbit, so that a script cannot outrun its limits. For scripts by others (`docs/scripting/authors.md`) the limit of memory ends a script before an allocation fails, and single texts, arrays, programs and regular expressions have a greatest length. One leak of its own is mended (a power of big integers that is broken off) A patch that does not fit the sources ends the build |
| TypeScript | 5.9.3 | npm tarball | Apache-2.0 | checks scripts, run by QuickJS; development only, never in the Player |
| ts-blank-space | 0.10.1 | npm tarball | Apache-2.0 | takes the types off scripts without moving lines; development only, never in the Player |
| miniaudio | 0.11.26 | `877ea4a7c260` | public domain or MIT-0 | decodes wav, mp3 and flac and drives the audio device in `audio`; its engine, node graph and resource manager are not built |
| libsodium | 1.0.23 | release file `libsodium-1.0.23.tar.gz`, SHA-256 `7a43b97568d3` | ISC | X25519, ChaCha20-Poly1305, SHA-256, HMAC and random numbers under the Noise handshake of network play (`engine/net`); only the files that these and `sodium_init` need are built. About 90 KB of the player (measured on this Mac by symbol addresses; the static library is 279 KB). |
| stb_vorbis (in miniaudio's `extras/`) | 1.22 | with miniaudio | public domain or MIT | decodes ogg Vorbis in `audio` |
| ACES (aces-dev) | 1.3 | `1256fee50ee3` | Academy licence, permissive; its text is in `tests/render/references/ACES_LICENSE.md` (also `docs/licenses/aces.txt`, which a distribution must carry) | the tone curve: `shaders/display.slang` and `engine/render/src/image.cpp` contain the published steps against violet blues and for darker reds, and two shares of colour taken out; no file is copied. For development `tests/render/tone_reference.py` is a port of the published SDR transform |
| Yoga | 3.2.1 | `042f5013152e` | MIT (`docs/licenses/yoga.txt`) | flexbox layout of text and menus in `ui`; its sources only |
| FreeType | 2.15.0 | release archive | FreeType License, one of its two (`docs/licenses/freetype-FTL.txt`); it asks that a product's documentation say it uses FreeType; the line is in `docs/licenses/game-credits.txt`, the text a game ships with | reads font files in `ui`; TrueType and CFF outlines only, without zlib, PNG, Brotli, embedded bitmaps, variable fonts or other formats |
| HarfBuzz | 15.2.0 | release archive | "Old MIT" (`docs/licenses/harfbuzz.txt`) | shapes text in `ui`; the one-file build with `HB_LEAN`; no subsetter, ICU, GLib or graphics back ends |
| Noto Sans | 2.015, Regular, unhinted | release archive, one file kept in `engine/ui/fonts` | SIL OFL 1.1 (`engine/ui/fonts/OFL.txt`) | the engine's own font, part of the binary |

## Code taken over

Small pieces of published code that are written into our own files. Formulas from papers are not listed; the file that uses one names it.
Each licence was read at its source on 2026-12-24. The notices that have to go with a product are in `docs/licenses/small-code.txt`.

| Code | Author, source | License | Where |
|---|---|---|---|
| PCG, the 32-bit output permutation RXS-M-XS with its multiplier and increment | Melissa O'Neill, [pcg-c](https://github.com/imneme/pcg-c), `include/pcg_variants.h` | MIT or Apache-2.0; we take MIT | `hash` in `shaders/common.slang`, `shaders/radiance/realtime/gi_math.slang`, `shaders/radiance/rt_scene/rt_scene.slang` |
| pcg4d, four random numbers from four | Mark Jarzynski and Marc Olano (JCGT 9(3), 2020), [PCG3D](https://github.com/markjarzynski/PCG3D), `pcg4d.hlsl` | MIT | `Random` in `shaders/radiance/reference/path_trace.slang` |
| Owen scrambling by a hash. The form is that of Laine and Karras (2011), the constants are Vegdahl's | Nathan Vegdahl, [sobol_burley](https://github.com/cessen/sobol_burley), `src/parts.rs`. His article on it is under CC BY-SA, so the library is the source | MIT or Apache-2.0; we take MIT | `owen_scramble` in `shaders/radiance/realtime/gi_math.slang` |
| Three 32-bit primes of xxHash, as constants only | Yann Collet, [xxHash](https://github.com/Cyan4973/xxHash) | BSD-2-Clause | `shaders/tiles.slang`, `shaders/water.slang` |
| A multiplier and two shifts from hash-prospector | Christopher Wellons, [hash-prospector](https://github.com/skeeto/hash-prospector) | public domain (Unlicense) | `corner` in `shaders/water.slang` |
| splitmix64 | Sebastiano Vigna, [splitmix64.c](https://prng.di.unimi.it/splitmix64.c) | public domain (dedication in the file) | `engine/core/src/id.cpp`, `engine/render/src/specks.cpp`, `engine/nexus/src/commands_scene.cpp` |
| Tables of sunlight and of ozone's absorption, 360 to 830 nm | Eric Bruneton, [precomputed_atmospheric_scattering](https://github.com/ebruneton/precomputed_atmospheric_scattering) (2017) | BSD-3-Clause | development only: `tests/render/sky_reference.py` |
| Fit of the ACES curve, one line | Krzysztof Narkowicz, [ACES Filmic Tone Mapping Curve](https://knarkowicz.wordpress.com/2016/01/06/aces-filmic-tone-mapping-curve/) (2016) | CC0 or MIT | development only: `tests/radiance/realtime/lab/lab.cpp`, `tests/radiance/reflections/compare.py`, `benchmarks/compare/metrics.py` |

## Add-on for Godot

Only in `integrations/godot`, built when `AETHER_GODOT` names the folder. No module of the engine uses it.

| Library | Version | Source | Licence | Purpose |
|---|---|---|---|---|
| godot-cpp | godot-4.5-stable | https://github.com/godotengine/godot-cpp | MIT | C++ side of Godot's extension interface; linked into `aether_godot.dylib` |

## Tools of the Windows build

On the machine that builds for Windows (x86-64). None of them is part of what a game ships with, except Microsoft's runtime
libraries. Licences read at the official repositories on 2026-12-24; Microsoft's terms and that of patch were not read.

| Tool | Version | Source | Licence | Purpose |
|---|---|---|---|---|
| Visual Studio Community 2026: MSVC toolset, runtime libraries, linker | 18.13.2; toolset 14.52.37025 | Visual Studio Installer, component VC.Tools.x86.x64 | Microsoft Software License Terms | headers, C++ library and linker; its compiler builds nothing here |
| Windows SDK | 10.0.26100 | the same, component Windows11SDK.26100 | Microsoft Software License Terms | headers and import libraries of the system |
| clang-cl (LLVM) | 22.1.3 | the same, component VC.Llvm.Clang | Apache-2.0 WITH LLVM-exception | the compiler |
| CMake | 4.3.1-msvc1 | the same, component VC.CMake.Project | BSD-3-Clause | configures |
| Ninja | 1.13.2 | the same | Apache-2.0 | builds |
| Python | 3.14.11 | https://api.nuget.org/v3-flatcontainer/python/3.14.11/python.3.14.11.nupkg, SHA-256 `8a4fa1ea5416120d30b6488ac4757cd0ccca3f132e3b7da22d696ccad30090ae` | PSF-2.0 | scripts of build and tests |
| ccache | 4.14.4 | https://github.com/ccache/ccache/releases/download/v4.14.4/ccache-4.14.4-windows-x86_64.zip, SHA-256 `e3084bd3660319dd27d561edb95e33a926b11ca1617985ea50ed8a2ec24fe80e` | GPL-3.0-or-later, a program that is only run | keeps what was compiled |
| patch (of Git for Windows) | with Git for Windows | was on the machine | GNU patch: GPL-3.0-or-later, from memory; a program that is only run | applies our changes to QuickJS |
