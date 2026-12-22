#!/bin/bash
# Compile every spike shader to every target; log status and wall time.
set -uo pipefail
cd "$(dirname "$0")/.."
SLANGC=../../.toolchain/slang/bin/slangc
mkdir -p out results
: > results/compile.tsv
entries() { case $1 in
  raster) echo "vertexMain:vertex fragmentMain:fragment";;
  rayquery_full) echo "computeMain:compute vertexMain:vertex fragmentMain:fragment";;
  mesh|mesh_shared_struct) echo "taskMain:amplification meshMain:mesh fragmentMain:fragment";;
  *) echo "computeMain:compute";; esac; }
now() { perl -MTime::HiRes=time -e 'printf "%.3f", time'; }
run() { # shader target outfile cmd...
  local s=$1 t=$2 f=$3; shift 3
  local t0 t1 rc; t0=$(now); "$@" > "out/$s.$t.log" 2>&1; rc=$?; t1=$(now)
  printf '%s\t%s\t%s\t%s\t%s\n' "$s" "$t" "$rc" "$(echo "($t1-$t0)*1000/1" | bc)" "$(grep -m1 -E 'error' "out/$s.$t.log" | cut -c1-150)" >> results/compile.tsv
  return $rc
}
for f in shaders/*.slang; do
  s=$(basename "$f" .slang)
  args=""; for e in $(entries $s); do args="$args -entry ${e%:*} -stage ${e#*:}"; done
  run $s metal x $SLANGC $f $args -target metal -o out/$s.metal && \
    run $s metallib x xcrun metal -std=metal3.2 -o out/$s.metallib out/$s.metal
  run $s spirv x $SLANGC $f $args -target spirv -o out/$s.spv
  run $s wgsl x $SLANGC $f $args -target wgsl -o out/$s.wgsl
  if [ -s out/$s.wgsl ] && command -v naga >/dev/null; then run $s naga-validate x naga out/$s.wgsl; fi
  for e in $(entries $s); do
    n=${e%:*}; st=${e#*:}
    run $s hlsl:$n x $SLANGC $f -entry $n -stage $st -target hlsl -profile sm_6_6 -o out/$s.$n.hlsl
    run $s dxil:$n x $SLANGC $f -entry $n -stage $st -target dxil -profile sm_6_6 -o out/$s.$n.dxil
  done
done
column -t -s$'\t' results/compile.tsv
if command -v spirv-val >/dev/null; then
  for f in out/*.spv; do
    if spirv-val --target-env vulkan1.3 "$f" > out/val.log 2>&1; then echo "$(basename "$f" .spv) valid"
    else echo "$(basename "$f" .spv) INVALID $(head -1 out/val.log | cut -c1-160)"; fi
  done | tee results/spirv_val.txt
fi
