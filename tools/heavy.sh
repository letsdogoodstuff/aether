#!/bin/bash
# Runs a command while holding a machine-wide lock, so only one heavy build or GPU benchmark runs at a time.
# Usage: tools/heavy.sh <command> [args...]
set -euo pipefail
if [ $# -eq 0 ]; then
  echo "usage: tools/heavy.sh <command> [args...]" >&2
  exit 2
fi
exec /usr/bin/lockf -k "${TMPDIR:-/tmp}/aether-heavy.lock" "$@"
