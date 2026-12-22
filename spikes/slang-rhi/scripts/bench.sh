#!/bin/bash
# Ray query throughput: Slang-generated MSL vs intrinsic wrapper vs hand-written MSL. Run via tools/heavy.sh.
set -euo pipefail
cd "$(dirname "$0")/.."
S=../../.toolchain/slang/bin/slangc
mkdir -p out
$S bench/trace.slang -entry closest -stage compute -entry anyhit -stage compute -target metal -o out/bench_slang.metal
$S bench/trace_intrinsic.slang -entry anyhit -stage compute -target metal -o out/bench_intrinsic.metal
xcrun metal -std=metal3.2 -o out/bench_slang.metallib out/bench_slang.metal
xcrun metal -std=metal3.2 -o out/bench_intrinsic.metallib out/bench_intrinsic.metal
xcrun metal -std=metal3.2 -o out/bench_native.metallib bench/trace_native.metal
xcrun clang++ -std=c++20 -fobjc-arc -O2 bench/bench.mm -framework Metal -framework Foundation -o out/bench
out/bench out "${1:-200000}"
