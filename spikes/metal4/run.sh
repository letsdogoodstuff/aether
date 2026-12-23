#!/bin/bash
# Compiles the shaders and the host, then runs every check with API validation, with shader validation, and without either.
set -uo pipefail
cd "$(dirname "$0")"; S=../../.toolchain/slang/bin/slangc; mkdir -p out results
c() { local n=$1; shift; "$S" "shaders/$n.slang" "$@" -target metal -o "out/$n.metal" && xcrun metal -std=metal4.0 -o "out/$n.metallib" "out/$n.metal"; }
c probe $(for e in rays write_args add_one busy fx_input; do echo -entry $e -stage compute; done) && c alpha -entry isect -stage compute -entry query -stage compute &&
c draw -entry vertexMain -stage vertex -entry meshMain -stage mesh -entry fragmentMain -stage fragment &&
xcrun clang++ -std=c++20 -fobjc-arc -O1 probe.mm -framework Metal -framework MetalFX -framework Foundation -o out/probe || exit 1
echo "== API validation"; MTL_DEBUG_LAYER=1 out/probe out 2>&1 | tee results/api_validation.txt
echo "== shader validation"; MTL_DEBUG_LAYER=1 MTL_SHADER_VALIDATION=1 out/probe out 2>&1 | tee results/shader_validation.txt
echo "== no validation (timings)"; out/probe out 2>&1 | tee results/no_validation.txt
