#!/bin/bash
# Builds and tests exactly one git tree, away from everybody's uncommitted work. The folder is kept: the next tree only
# rebuilds what differs. Files that are not in the tree are removed from it, so nothing uncommitted can help a test pass.
# Usage: tools/cleancheck.sh <tree-ish> <folder> [release debug asan ...]
#   GPU="regex" runs only these GPU tests, GPU=none none; default all.
set -uo pipefail
repo=$(git rev-parse --show-toplevel) || exit 2
tree=$(git rev-parse --verify "$1^{tree}") || exit 2
mkdir -p "$2" && folder=$(cd "$2" && pwd) || exit 2
shift 2
[ $# -eq 0 ] && set -- release debug
case "$folder/" in "$repo"/*) echo "the folder must be outside the repository" >&2; exit 2;; esac
if [ ! -f "$folder/.cleancheck" ] && [ -n "$(ls -A "$folder")" ]; then echo "$folder is not empty and not from this script" >&2; exit 2; fi
new=$(mktemp -d) && trap 'rm -rf "$new"' EXIT
git -C "$repo" archive "$tree" | tar x -C "$new" || exit 2
rsync -rlpc --delete --exclude=/build --exclude=/.cache --exclude=/.toolchain --exclude=/.cleancheck "$new"/ "$folder"/ || exit 2
echo "$tree" > "$folder/.cleancheck"
ln -sfn "$repo/.toolchain" "$folder/.toolchain"; mkdir -p "$folder/.cache"
for shared in downloads gltf-samples; do [ -d "$repo/.cache/$shared" ] && ln -sfn "$repo/.cache/$shared" "$folder/.cache/$shared"; done
cd "$folder" || exit 2
export CCACHE_BASEDIR="$folder" CCACHE_NOHASHDIR=1  # objects of other copies of the tree fit too
heavy="$repo/tools/heavy.sh"; logs="$folder/build/logs"; mkdir -p "$logs"; failed=0
fail() { echo "$1"; failed=1; }

for p in "$@"; do cmake --preset "$p" > "$logs/configure_$p.txt" 2>&1 & done; wait
for p in "$@"; do
  begun=$SECONDS
  if "$heavy" bash -c "s=\$SECONDS; cmake --build --preset $p > '$logs/build_$p.txt' 2>&1; r=\$?; echo \$((SECONDS - s)) > '$logs/seconds_$p.txt'; exit \$r"
  then echo "$p: built in $(cat "$logs/seconds_$p.txt") s, after $((SECONDS - begun - $(cat "$logs/seconds_$p.txt"))) s of waiting"
  else fail "$p: BUILD FAILED"; grep -E "error:|FAILED|CMake Error" "$logs/build_$p.txt" "$logs/configure_$p.txt" | head -6 | cut -c1-240; fi
done
[ $failed = 0 ] || exit 1

report() {  # name, log
  local line; line=$(grep -E "tests passed|No tests were found" "$2")
  case "$line" in 100%*) echo "$1: $line";; *) fail "$1: ${line:-NO RESULT}"; grep -E "\*\*\*" "$2";; esac
}
for p in "$@"; do ctest --preset "$p" -LE gpu -j3 > "$logs/cpu_$p.txt" 2>&1 & done; wait
for p in "$@"; do report "$p, without GPU" "$logs/cpu_$p.txt"; done
gpu_presets=(); for p in "$@"; do case "$p" in asan|tsan) ;; *) gpu_presets+=("$p");; esac; done
# These check how long something takes, so nothing else may use the GPU meanwhile. The others compare results.
timed='^(rhi\.(sync|raytracing|images|window|chain)|window\.|render\.(live|bridge)|shader\.|reference\.transport)'
if [ "${GPU:-}" != none ] && [ ${#gpu_presets[@]} -gt 0 ]; then
  if [ -n "${GPU:-}" ]; then
    for p in "${gpu_presets[@]}"; do "$heavy" ctest --preset "$p" -L gpu -R "$GPU" -j1 > "$logs/gpu_$p.txt" 2>&1; report "$p, GPU, only $GPU" "$logs/gpu_$p.txt"; done
  else
    "$heavy" bash -c 'logs=$1 timed=$2; shift 2; for p in "$@"; do ctest --preset "$p" -L gpu -E "$timed" -j1 > "$logs/gpu_$p.txt" 2>&1 & done; wait' gpu-tests "$logs" "$timed" "${gpu_presets[@]}"
    for p in "${gpu_presets[@]}"; do report "$p, GPU, results" "$logs/gpu_$p.txt"; done
    for p in "${gpu_presets[@]}"; do "$heavy" ctest --preset "$p" -L gpu -R "$timed" -j1 > "$logs/timed_$p.txt" 2>&1; report "$p, GPU, timing" "$logs/timed_$p.txt"; done
  fi
fi
[ $failed = 0 ] && echo "ALL PASSED: tree $tree in $folder"
exit $failed
