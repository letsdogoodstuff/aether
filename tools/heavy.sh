#!/bin/bash
# Runs one heavy command at a time on this machine (full builds, GPU benchmarks, captures).
# Usage: tools/heavy.sh <command> [args...]     tools/heavy.sh --report [minutes]: who waited and who worked, by command
# AETHER_HEAVY_FIRST=1 passes the queue: only for tools/cleancheck.sh and for what the lead names, or it helps nobody.
lock="${TMPDIR:-/tmp}/aether-heavy.lock"; log="${TMPDIR:-/tmp}/aether-heavy.log"
if [ "${1:-}" = --report ]; then
  awk -F'\t' -v since="$(($(date +%s) - ${2:-30} * 60))" '$1 >= since { n[$4]++; w[$4] += $2; h[$4] += $3; busy += $3; if ($2 > most) most = $2 }
    END { for (c in n) printf "%6d s held %6d s waited %4d runs  %s\n", h[c], w[c], n[c], c | "sort -rn | head -25"; close("sort -rn | head -25"); printf "held in total: %d s, longest wait %d s\n", busy, most }' "$log"
  exit
fi
[ $# -gt 0 ] || { echo "usage: tools/heavy.sh <command> [args...]" >&2; exit 64; }
# Beside every run, tools/memwatch.cpp says how much memory the CPU moved: much of it slows the GPU, so such timings do not count.
export AETHER_HEAVY_ASKED="$(date +%s)" AETHER_HEAVY_LOG="$log" AETHER_HEAVY_WATCH="$(cd "$(dirname "$0")" && pwd)/memwatch.cpp"
# Usual jobs queue at a door of their own first, so that at most one of them stands before a job that goes first.
door=(/usr/bin/lockf -k "${TMPDIR:-/tmp}/aether-heavy-door.lock"); [ -z "${AETHER_HEAVY_FIRST:-}" ] || door=()
exec ${door[@]+"${door[@]}"} /usr/bin/lockf -k "$lock" /bin/bash -c '
  asked=$AETHER_HEAVY_ASKED log=$AETHER_HEAVY_LOG source=$AETHER_HEAVY_WATCH; unset AETHER_HEAVY_ASKED AETHER_HEAVY_LOG AETHER_HEAVY_WATCH
  watch="${log%/*}/aether-memwatch" beside=
  [ "$watch" -nt "$source" ] || { xcrun clang++ -std=c++23 -O2 "$source" -framework CoreFoundation -framework IOKit -o "$watch.new" && mv "$watch.new" "$watch"; } > /dev/null 2>&1
  begun=$(date +%s)
  [ -x "$watch" ] && { "$watch" --beside & beside=$!; }
  "$@"; code=$?
  [ -z "$beside" ] || { kill -TERM "$beside"; wait "$beside"; } 2> /dev/null
  what=$(printf "%s " "$@" | tr "\t\n" "  " | sed -E "s#/private/tmp/[^ ]*/scratchpad#S#g")
  printf "%s\t%s\t%s\t%s\n" "$(date +%s)" $((begun - asked)) $(($(date +%s) - begun)) "${what:0:110}" >> "$log"; exit $code' heavy "$@"
