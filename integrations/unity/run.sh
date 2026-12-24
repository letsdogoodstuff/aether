#!/bin/bash
# run.sh BUILD PROJECT PLAN OUT: goes through a plan in the player, without taking the focus. Times and pictures go to OUT.
set -e
here=$(cd "$(dirname "$0")" && pwd); build=$(cd "$1" && pwd); app=$(cd "$2" && pwd)/Player/aethertest.app; plan=$(cd "$(dirname "$3")" && pwd)/$(basename "$3")
mkdir -p "$4"; out=$(cd "$4" && pwd)
trap 'pkill -f "aethertest.app/Contents/MacOS"; exit 124' TERM INT HUP
open -g -n -W "$app" --args -logFile "$out/player.log" -screen-width 1920 -screen-height 1080 -screen-fullscreen 0 -monitor "${MONITOR:-1}" \
  -room "$here/room.txt" -plan "$plan" -out "$out" -shaders "$build/shaders" &
wait $!
grep -E "^RUN|\[aether\]|Exception|rror" "$out/player.log" | head -60
python3 "$here/analyse.py" "$out"
