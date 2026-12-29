#!/bin/sh
# Stage a complete, movable add-on, without a project's imports or build dependencies.
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
build=${AETHER_BUILD:-"$here/../../build/release"}
dest=${1:?Provide a new directory ending in addons/aether}
exec python3 -B "$here/kit_build.py" stage "$build" "$dest"
