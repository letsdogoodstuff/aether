#!/bin/bash
# Builds and runs the whole spike under the machine-wide lock. Usage: run.sh [json name] [extra metal-rt options]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; json="${1:-results.json}"; shift || true
[ $# -eq 0 ] && set -- --all --rounds 6 --samples 12
exec "$here/../../tools/heavy.sh" bash -c '
  here="$1"; json="$2"; shift 2
  cmake -S "$here" -B "$here/build" -G Ninja >/dev/null && ninja -C "$here/build" -j6
  env="$here/results/${json%.json}.environment.txt"; mkdir -p "$here/results"
  snap() { echo "== $1 $(date)"; uptime; ps -Ao pcpu,comm | sort -nr | head -6
    for i in 1 2 3 4 5 6 7 8 9 10; do ioreg -r -d 1 -c IOAccelerator | grep -oE "\"Device Utilization %\"=[0-9]+"; sleep 0.5; done | paste -sd" " -; }
  snap before > "$env"
  "$here/build/metal-rt" --out "$here/results" --json "$json" "$@"
  snap after >> "$env"' _ "$here" "$json" "$@"
