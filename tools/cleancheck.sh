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
export AETHER_HEAVY_FIRST=1  # everybody waits for what this decides
export AETHER_HEAVY_LIMIT=1800  # all builds of a tree in one turn, or all tests
heavy="$repo/tools/heavy.sh"; logs="$folder/build/logs"; mkdir -p "$logs"; failed=0
fail() { echo "$1"; failed=1; }

for p in "$@"; do cmake --preset "$p" > "$logs/configure_$p.txt" 2>&1 & done; wait
# All builds take one turn at the lock, and none if this very tree was built here before.
stale=(); for p in "$@"; do [ "$(cat "build/$p/.built_tree" 2>/dev/null)" = "$tree" ] || { stale+=("$p"); rm -f "build/$p/.built_tree"; }; done
begun=$SECONDS; rm -f "$logs"/built_*.txt
[ ${#stale[@]} -eq 0 ] || AETHER_HEAVY_KIND=build "$heavy" bash -c 'logs=$1; shift; for p in "$@"; do s=$SECONDS; cmake --build --preset "$p" > "$logs/build_$p.txt" 2>&1; echo $? $((SECONDS - s)) > "$logs/built_$p.txt"; done' builds "$logs" "${stale[@]}"
for p in ${stale[@]+"${stale[@]}"}; do
  code=none seconds=0; [ -f "$logs/built_$p.txt" ] && read -r code seconds < "$logs/built_$p.txt"
  if [ "$code" = 0 ]; then echo "$p: built in $seconds s"; echo "$tree" > "build/$p/.built_tree"
  else fail "$p: BUILD FAILED"; grep -E "error:|FAILED|CMake Error" "$logs/build_$p.txt" "$logs/configure_$p.txt" | head -6 | cut -c1-240; fi
done
echo "builds done after $((SECONDS - begun)) s, waiting included"
[ $failed = 0 ] || exit 1

report() {  # name, log
  local line skipped; line=$(grep -E "tests passed|No tests were found" "$2")
  case "$line" in 100%*) echo "$1: $line";; *) fail "$1: ${line:-NO RESULT}"; grep -E "\*\*\*" "$2" | grep -v "\*\*\*Skipped";; esac
  skipped=$(sed -nE 's/^[[:space:]]*[0-9]+ - (.*) \((Skipped|Disabled)\).*/\1/p' "$2")  # ctest counts these as passed
  [ -z "$skipped" ] || echo "$1: $(echo "$skipped" | wc -l | tr -d ' ') of them SKIPPED, so not tested: $(echo "$skipped" | paste -sd ' ' -)"
}
gpu_presets=(); for p in "$@"; do case "$p" in asan|tsan) ;; *) gpu_presets+=("$p");; esac; done
# These check how long something takes, so nothing else may use the GPU meanwhile. The others compare results.
timed='^(rhi\.(sync|raytracing|images|window|chain)|window\.|render\.(live|bridge)|shader\.|reference\.submission)'
rm -f "$logs"/cpu_*.txt "$logs"/gpu_*.txt "$logs"/timed_*.txt  # nothing old can pass for a result of this run
# Waiting for the lock takes longest, so every step queues at once and waits side by side; each still runs alone.
kind=${GPU:-all}; [ ${#gpu_presets[@]} -gt 0 ] || kind=none
if [ "$kind" = all ]; then
  # A turn for each preset: together they went over the limit of one, and the debug tests that had not come yet were never run.
  for p in "${gpu_presets[@]}"; do AETHER_HEAVY_KIND=results AETHER_HEAVY_LIMIT=3000 "$heavy" ctest --preset "$p" -L gpu -E "$timed" -j1 > "$logs/gpu_$p.txt" 2>&1 & done
elif [ "$kind" != none ]; then
  for p in "${gpu_presets[@]}"; do "$heavy" ctest --preset "$p" -L gpu -R "$GPU" -j1 > "$logs/gpu_$p.txt" 2>&1 & done
fi
cpu=(); for p in "$@"; do ctest --preset "$p" -LE gpu -j3 > "$logs/cpu_$p.txt" 2>&1 & cpu+=($!); done; wait "${cpu[@]}"
for p in "$@"; do report "$p, without GPU" "$logs/cpu_$p.txt"; done
python3 tools/forgotten_tests.py "build/$1" > "$logs/forgotten.txt" 2>&1 || failed=1; tail -8 "$logs/forgotten.txt"
if [ "$kind" = all ]; then for p in "${gpu_presets[@]}"; do "$heavy" ctest --preset "$p" -L gpu -R "$timed" -j1 > "$logs/timed_$p.txt" 2>&1 & done; fi
wait
if [ "$kind" != none ]; then
  for p in "${gpu_presets[@]}"; do report "$p, GPU, $([ "$kind" = all ] && echo results || echo "only $kind")" "$logs/gpu_$p.txt"; done
  if [ "$kind" = all ]; then for p in "${gpu_presets[@]}"; do report "$p, GPU, timing" "$logs/timed_$p.txt"; done; fi
fi
# A test can vanish without failing, by a condition in a CMake file: what the last tree that passed here had and this one has not.
for p in "$@"; do
  ctest --test-dir "build/$p" -N 2>/dev/null | sed -nE 's/^ *Test +#[0-9]+: (.*)$/\1/p' | sort > "$logs/tests_$p.new"
  gone=$([ ! -f "$logs/tests_$p.txt" ] || comm -23 "$logs/tests_$p.txt" "$logs/tests_$p.new")
  [ -z "$gone" ] || echo "$p: tests that were here last time are GONE: $(echo "$gone" | paste -sd ' ' -)"
  [ $failed != 0 ] || mv "$logs/tests_$p.new" "$logs/tests_$p.txt"
done
[ $failed = 0 ] && echo "ALL PASSED: tree $tree in $folder"
exit $failed
