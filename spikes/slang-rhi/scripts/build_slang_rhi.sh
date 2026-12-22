#!/bin/bash
# Build shader-slang/slang-rhi (Metal backend + tests) against the local Slang, then run its Metal ray tracing
# and bindless tests. Downloads only Apple's metal-cpp (hash-pinned by slang-rhi). Run via tools/heavy.sh.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
R="$ROOT/.toolchain/repos/slang-rhi"; SL="$ROOT/.toolchain/slang"
cmake -S "$R" -B "$R/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DSLANG_RHI_FETCH_SLANG=OFF -DSLANG_RHI_SLANG_INCLUDE_DIR="$SL/include" -DSLANG_RHI_SLANG_BINARY_DIR="$SL" \
  -DSLANG_RHI_ENABLE_VULKAN=OFF -DSLANG_RHI_ENABLE_WGPU=OFF -DSLANG_RHI_ENABLE_CPU=OFF -DSLANG_RHI_ENABLE_CUDA=OFF \
  -DSLANG_RHI_BUILD_EXAMPLES=OFF -DSLANG_RHI_BUILD_TESTS=ON -DSLANG_RHI_BUILD_TESTS_WITH_GLFW=OFF
time cmake --build "$R/build" -j6
