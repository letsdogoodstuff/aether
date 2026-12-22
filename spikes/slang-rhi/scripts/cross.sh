#!/bin/bash
# Fallback (a): SPIR-V (from compile_all.sh) -> SPIRV-Cross MSL -> metallib.
set -uo pipefail
cd "$(dirname "$0")/.."
X=../../.toolchain/repos/SPIRV-Cross/build/spirv-cross
for s in rayquery:main rayquery_full:computeMain compute:main paramblock:main bindless_array:main bindless_handle:main wave:main; do
  n=${s%:*}
  if $X out/$n.spv --msl --msl-version 30100 --msl-argument-buffers --msl-argument-buffer-tier 2 --entry ${s#*:} --stage comp \
       --output out/$n.cross.metal > out/$n.cross.log 2>&1 && xcrun metal -std=metal3.1 -o out/$n.cross.metallib out/$n.cross.metal >> out/$n.cross.log 2>&1
  then echo "$n ok"; else echo "$n FAIL $(grep -m1 -iE 'error|exception' out/$n.cross.log)"; fi
done
