#!/bin/bash
# Build the Metal test host and execute all compiled Slang shaders. Run compile_all.sh first.
set -euo pipefail
cd "$(dirname "$0")/.."
xcrun clang++ -std=c++20 -fobjc-arc -O1 host/run_tests.mm -framework Metal -framework Foundation -o out/run_tests
MTL_DEBUG_LAYER=1 MTL_SHADER_VALIDATION=${MTL_SHADER_VALIDATION:-0} out/run_tests out "$@"
