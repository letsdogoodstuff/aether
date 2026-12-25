#!/bin/bash
# A table between this Mac and a Windows PC: the PC hosts, this Mac joins by the address the host shows, both play the
# sample, and each side's heard events are checked. Nothing here holds an address or a name of a computer.
# Usage: tools/lan_test.sh <on.sh> <aether.exe on the PC> <a folder on the PC that may be written> [aether on this Mac]
#   on.sh: runs PowerShell on the PC (`on.sh - < script`, `on.sh copy LOCAL REMOTE`), see the notes of that computer.
# What the system may ask (network.md): Windows asks on the PC whether aether.exe may be reached; macOS asks on this Mac
# whether the terminal may use the local network. Someone has to be there to answer: a first run may fail for that alone.
# Over a mesh network (100.64/10) macOS asks nothing. Never run before 2026-12-24: the PC was not there.
set -u
[ $# -ge 3 ] || { sed -n 2,9p "$0" >&2; exit 64; }
on=$1 exe=$2 far=$3 mac=${4:-build/release/bin/aether}
root=$(cd "$(dirname "$0")/.." && pwd)
here=$(mktemp -d) || exit 2
keys=$(mktemp -d) || exit 2  # a key for this test only, not the one in this person's application data
cp -R "$root/samples/table/." "$here/"
fail() { echo "FAILED: $*" >&2; exit 1; }

"$on" "New-Item -ItemType Directory -Force '$far' | Out-Null" || fail "the PC does not answer"
"$on" copy "$root/samples/table" "$far/table" || fail "the sample cannot be copied"
# The engine runs as long as this shell does; its end is its own.
"$on" "& '$exe' run --headless --mute --play --lan --project '$far/table'" > "$here/pc.log" 2>&1 &
pc=$!
"$mac" run --headless --mute --play --lan --identity "$keys/player.key" --project "$here" > "$here/mac.log" 2>&1 &
own=$!
trap 'kill $own $pc 2>/dev/null; "$on" "Get-Process aether -ErrorAction SilentlyContinue | Where-Object { \$_.Path -eq (Resolve-Path \"$exe\").Path } | Stop-Process" >/dev/null 2>&1' EXIT

# A command of the engine on either side; the arguments are JSON without single quotes.
pc_call() { "$on" "& '$exe' call $1 '${2:-{\}}' --project '$far/table'"; }
mac_call() { local args=${2:-}; [ -n "$args" ] || args='{}'; "$mac" call "$1" "$args" --project "$here"; }
field() { python3 -I -c 'import json,sys
v = json.load(sys.stdin)["result"]
for k in sys.argv[1].split("."): v = v[int(k)] if isinstance(v, list) else v[k]
print(v)' "$1"; }
until_says() { local n; for n in $(seq 40); do "$1" sim.recording | grep -q "$2" && return 0; sleep 0.5; done; return 1; }

sleep 8
pc_call ui.press '{\"name\":\"Host a table\"}' >/dev/null || fail "the PC cannot host; see $here/pc.log"
sleep 1
code=$(pc_call net.code | field code) || fail "no room code"
at=$(pc_call net.addresses | field addresses.0) || fail "the host says no address: was it run with --lan?"
echo "the host shows $at"
mac_call net.join "{\"address\":\"$at\",\"name\":\"Mac\",\"code\":\"$code\"}" >/dev/null || fail "net.join"
until_says mac_call joined || fail "not let in within 20 s: $(mac_call sim.recording | grep -o '"reason":"[^"]*"' | head -1)"
mac_call ui.press '{"name":"Roll"}' >/dev/null
until_says pc_call message || fail "the host heard nothing of the roll"
until_says mac_call message || fail "nothing came back from the host"
mac_call capture '{"width":960,"height":540,"name":"mac-at-the-table"}' >/dev/null
echo "PASSED: joined over the network, a roll there and its answer back. Picture and logs: $here"
