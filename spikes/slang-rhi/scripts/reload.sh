#!/bin/bash
# In-process compile/reload timing and reflection. Run via tools/heavy.sh.
set -euo pipefail
cd "$(dirname "$0")/.."
SL=$PWD/../../.toolchain/slang
mkdir -p out
xcrun clang++ -std=c++20 -fobjc-arc -O2 host/reload.mm -I "$SL/include" -L "$SL/lib" -lslang-compiler -Wl,-rpath,"$SL/lib" \
  -framework Metal -framework Foundation -o out/reload
out/reload shaders
