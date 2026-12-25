#!/bin/bash
# The first try between two computers: a Windows PC and this Mac, both engines headless, both sides scripted.
#
# Usage: tools/lan_test.sh <on.sh> <aether.exe on the PC> <a folder on the PC that may be written> [aether on this Mac]
#        tools/lan_test.sh --local [aether]     both ends on this Mac, over 127.0.0.1: tries this script, not the network
#   on.sh: runs PowerShell on the PC (`on.sh - < script`, `on.sh copy LOCAL REMOTE`), see the notes of that computer.
#
# What each side does and what must come out ("ok" lines; the first that fails ends the run):
#   Part 1, the PC hosts, the Mac joins.
#     1  the PC shows a room code and an address                     the address is one of the private network (100.64/10)
#     2  the Mac joins with a wrong code                             "failed", and nobody at the host's table
#     3  the Mac joins, address and code pasted with blanks around   "joined"
#     4  the Mac rolls                                               the host hears it, the Mac hears the answer
#     5  the Mac hangs up and joins again, same key                  the host hears "join" with the same `who`
#     6  the Mac's engine stands still, a second one joins with      the host hears "back", not "leave", same `who`
#        the same key
#   Part 2, the Mac hosts under the crash guard, the PC joins (the guard and C++ games are not on Windows).
#     7  the PC joins with a wrong code, then with the right one     "failed", then "joined"
#     8  the PC's player.key                                         one entry in its access list: that user, none inherited
#     9  the Mac's game crashes                                      the guard goes on; the PC hears "lost"
#    10  the PC joins again with the same code                       let in, and the game says the guest "is back"
#
# Touches no file of the person's own: projects, keys (--identity) and the list of allowed C++ (AETHER_USER_FOLDER) are in
# new folders; on the PC, under the folder given. On the PC a firewall rule lets the port in from 100.64/10 alone and is
# taken away at the end, also when the run is stopped half way (it needs an administrator; an SSH run shows nobody the usual
# question). Its name is printed: if this shell is killed outright or the PC cannot be reached, remove it there by hand with
#   Remove-NetFirewallRule -DisplayName '<name>'
# Someone may have to answer on this Mac: its firewall, if on, asks when the PC first knocks in part 2.
# What a run cannot show: two machines behind one home router (this goes over the private network between them), a line that
# drops by itself, a window and a person typing, what Windows asks a player who has no rule, speed or loss on a bad line.
set -u
local=0
if [ "${1:-}" = --local ]; then
    local=1
    mac=${2:-build/release/bin/aether}
else
    [ $# -ge 3 ] || { sed -n 2,7p "$0" >&2; exit 64; }
    on=$1 exe=$2 mac=${4:-build/release/bin/aether}
    far=$3/aether-lan-test  # a folder of this script's own: what is in it goes
fi
port=${PORT:-47800}
root=$(cd "$(dirname "$0")/.." && pwd)
here=$(mktemp -d) || exit 2
mkdir "$here/host" "$here/guest" "$here/second" "$here/keys" "$here/user" || exit 2
export AETHER_USER_FOLDER="$here/user"  # where "this project's C++ may run" is remembered
export AETHER_SNAPSHOT_SECONDS=1

# The sample, with the port of this run; the hosting copy of part 2 has a line of C++ that crashes on request.
for copy in host guest second; do
    cp -R "$root/samples/table/." "$here/$copy/"
    printf '{"enabled": true, "port": %s, "lan": true}\n' "$port" > "$here/$copy/network.json"
done
cp -R "$here/host" "$here/crashing"
mkdir -p "$here/crashing/game"
cat > "$here/crashing/game/game.cpp" <<'CPP'
#include <aether/game.h>
volatile int* nowhere = nullptr;
AETHER_GAME(game) { game.fn("boom", [](aether::Args) { *nowhere = 1; return 0; }); }
CPP

pids=()
rule="aether lan test $port"
fail() { echo "FAILED: $*   (logs: $here)" >&2; exit 1; }
ok() { echo "ok  $*"; }
finish() {
    local p
    for p in ${pids[@]+"${pids[@]}"}; do kill -CONT "$p" 2>/dev/null; kill "$p" 2>/dev/null; done
    # The engine under a guard is its child.
    pkill -f -- "--project $here/" 2>/dev/null
    [ $local = 1 ] && return
    stop_far
    "$on" "Remove-NetFirewallRule -DisplayName '$rule' -ErrorAction SilentlyContinue; if (Get-NetFirewallRule -DisplayName '$rule' -ErrorAction SilentlyContinue) { exit 1 }" >/dev/null 2>&1 \
        || echo "THE FIREWALL RULE MAY STILL BE ON THE PC: remove it there with  Remove-NetFirewallRule -DisplayName '$rule'" >&2
}
trap finish EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

# run_mac NAME FOLDER [more words]: an engine in the background; $last is its process.
run_mac() {
    local name=$1 folder=$2; shift 2
    "$mac" run --headless --mute --play --project "$here/$folder" "$@" > "$here/$name.log" 2>&1 &
    last=$!
    pids+=("$last")
}
# call FOLDER COMMAND [JSON without single quotes]
call() { local args=${3:-}; [ -n "$args" ] || args='{}'; "$mac" call "$2" "$args" --project "$here/$1"; }

if [ $local = 1 ]; then
    open=()  # without --lan an engine listens on this machine alone
    far_run() { "$mac" run --headless --mute --play ${open[@]+"${open[@]}"} --identity "$here/keys/far.key" --project "$here/$1" > "$here/$2.log" 2>&1 & far_pid=$!; pids+=("$far_pid"); }
    far_call() { call "$far_folder" "$@"; }
    stop_far() { kill "$far_pid" 2>/dev/null; wait "$far_pid" 2>/dev/null; }
else
    open=(--lan)
    "$on" "New-Item -ItemType Directory -Force '$far' | Out-Null; Remove-Item -Recurse -Force '$far/table', '$far/keys' -ErrorAction SilentlyContinue" || fail "the PC does not answer"
    "$on" copy "$here/host" "$far/table" || fail "the sample cannot be copied"
    echo "the firewall rule on the PC for this run: $rule"
    "$on" "New-NetFirewallRule -DisplayName '$rule' -Direction Inbound -Action Allow -Protocol TCP -LocalPort $port -RemoteAddress 100.64.0.0/10 -Program (Resolve-Path '$exe').Path | Out-Null" || fail "no firewall rule: is the user an administrator on the PC?"
    # The engine runs as long as its shell does.
    far_run() { "$on" "& '$exe' run --headless --mute --play --lan --identity '$far/keys/player.key' --project '$far/table'" > "$here/$2.log" 2>&1 & far_pid=$!; pids+=("$far_pid"); }
    far_call() { local args=${2:-}; [ -n "$args" ] || args='{}'; "$on" "& '$exe' call $1 '${args//\"/\\\"}' --project '$far/table'"; }
    stop_far() { "$on" "Get-Process aether -ErrorAction SilentlyContinue | Where-Object { \$_.Path -eq (Resolve-Path '$exe').Path } | Stop-Process" >/dev/null 2>&1; }
fi

py() { python3 -I -c "$@"; }
field() { py 'import json,sys
v = json.load(sys.stdin)["result"]
for k in sys.argv[1].split("."): v = v[int(k)] if isinstance(v, list) else v[k]
print(v)' "$1"; }
# The network events a run has heard, one "type who reason" a line.
events() { py 'import json,sys
def walk(v):
    if isinstance(v, dict):
        if isinstance(v.get("type"), str) and ("peer" in v or "reason" in v or "name" in v or "who" in v): print(v["type"], v.get("who") or "-", v.get("reason") or "")
        for x in v.values(): walk(x)
    elif isinstance(v, list):
        for x in v: walk(x)
walk(json.load(sys.stdin))'; }
# until_count N WHAT command...: until the command's output has N lines that begin with WHAT, or 30 s.
until_count() { local want=$1 what=$2 n; shift 2; for n in $(seq 60); do [ "$("$@" 2>/dev/null | grep -c "^$what")" -ge "$want" ] && return 0; sleep 0.5; done; return 1; }
up() { local n; for n in $(seq 80); do "$@" status >/dev/null 2>&1 && return 0; sleep 0.5; done; return 1; }
# The first screen is there after the first tick.
press() { local n; for n in $(seq 40); do "$@" >/dev/null 2>&1 && return 0; sleep 0.5; done; return 1; }
heard_far() { far_call sim.recording | events; }
heard() { call "$1" sim.recording | events; }
# The address to type: the one of the private network between the two machines.
private() { py 'import json,sys,ipaddress
for a in json.load(sys.stdin)["result"]["addresses"]:
    if ipaddress.ip_address(a.rsplit(":",1)[0]) in ipaddress.ip_network("100.64.0.0/10"): print(a); break'; }
# join_args ADDRESS CODE NAME
join_args() { printf '{"address":"%s","code":"%s","name":"%s"}' "$1" "$2" "$3"; }
wrong_code=ZZZZ-ZZZZ-ZZZZ-ZZZZ

echo "== part 1: the PC hosts, the Mac joins"
far_folder=host
far_run host far-host
up far_call || fail "the host's engine does not answer"
press far_call ui.press '{"name":"Host a table"}' || fail "the host cannot press its button"
sleep 1
code=$(far_call net.code | field code) || fail "no room code"
if [ $local = 1 ]; then at=127.0.0.1:$port
else at=$(far_call net.addresses | private); [ -n "$at" ] || fail "the host shows no address in 100.64/10: $(far_call net.addresses)"
fi
ok "1  the host shows a code, and the guest will type $at"

run_mac mac guest ${open[@]+"${open[@]}"} --identity "$here/keys/mac.key"
first=$last
up call guest || fail "the Mac's engine does not answer"
call guest net.join "$(join_args "$at" $wrong_code Mac)" >/dev/null || fail "net.join"
until_count 1 failed heard guest || fail "a wrong code brought no 'failed': $(heard guest)"
[ "$(heard_far | grep -c '^join ')" = 0 ] || fail "somebody with a wrong code sits at the table"
ok "2  wrong code: failed ($(heard guest | grep '^failed' | head -1 | cut -d' ' -f3-))"

call guest net.join "$(join_args "  $at  \\r\\n" "  $code \\t" Mac)" >/dev/null || fail "net.join with blanks"
until_count 1 joined heard guest || fail "not let in: $(heard guest)"
until_count 1 join heard_far || fail "the host heard no join"
who=$(heard_far | awk '$1 == "join" { print $2; exit }')
[ ${#who} = 32 ] || fail "the host's join has no who: $(heard_far)"
ok "3  joined with blanks around address and code"

messages=$(heard_far | grep -c '^message')
call guest ui.press '{"name":"Roll"}' >/dev/null || fail "the guest cannot roll"
until_count $((messages + 1)) message heard_far || fail "the host heard nothing of the roll"
until_count 1 message heard guest || fail "nothing came back from the host"
ok "4  a roll there and its answer back"

call guest net.leave >/dev/null || fail "net.leave"
until_count 1 leave heard_far || fail "the host did not hear the guest go"
call guest net.join "$(join_args "$at" "$code" Mac)" >/dev/null || fail "net.join again"
until_count 2 join heard_far || fail "not let in again: $(heard guest)"
[ "$(heard_far | awk '$1 == "join"' | tail -1 | cut -d' ' -f2)" = "$who" ] || fail "came back as somebody else: $(heard_far)"
ok "5  hung up and came back: the same who"

kill -STOP "$first"  # its connection stays, and nothing answers on it
run_mac mac-second second ${open[@]+"${open[@]}"} --identity "$here/keys/mac.key"
second=$last
up call second || fail "the second engine does not answer"
call second net.join "$(join_args "$at" "$code" Mac)" >/dev/null || fail "net.join of the second"
until_count 1 back heard_far || fail "no 'back' (more than 15 s went by if the host says 'leave'): $(heard_far)"
[ "$(heard_far | awk '$1 == "back"' | tail -1 | cut -d' ' -f2)" = "$who" ] || fail "'back' with another who"
[ "$(heard_far | grep -c '^leave ')" = 1 ] || fail "the host heard a 'leave' as well: $(heard_far)"
ok "6  the same key while the old connection was held: back, the same who"
kill -CONT "$first"; kill "$first" "$second" 2>/dev/null; wait "$first" "$second" 2>/dev/null
far_call capture '{"width":960,"height":540,"name":"at-the-table"}' >/dev/null 2>&1
stop_far

echo "== part 2: the Mac hosts under the crash guard, the PC joins"
run_mac mac-host crashing ${open[@]+"${open[@]}"} --guard --trust-code --identity "$here/keys/host.key"
guard=$last
up call crashing || fail "the Mac's host does not answer"
press call crashing ui.press '{"name":"Host a table"}' || fail "the Mac cannot host"
sleep 1
code=$(call crashing net.code | field code) || fail "no room code"
if [ $local = 1 ]; then at=127.0.0.1:$port
else at=$(call crashing net.addresses | private); [ -n "$at" ] || fail "this Mac shows no address in 100.64/10"
fi
far_folder=guest
far_run guest far-guest
up far_call || fail "the PC's engine does not answer"
far_call net.join "$(join_args "$at" $wrong_code PC)" >/dev/null || fail "net.join on the PC"
until_count 1 failed heard_far || fail "a wrong code brought no 'failed'"
far_call net.join "$(join_args "$at" "$code" PC)" >/dev/null || fail "net.join on the PC"
until_count 1 joined heard_far || fail "not let in (on this Mac: did the firewall ask?): $(heard_far)"
ok "7  from the other side: wrong code failed, right code joined"

if [ $local = 1 ]; then
    mode=$(stat -f %Lp "$here/keys/far.key") || fail "the guest made no player.key"
    [ "$mode" = 600 ] || fail "player.key has mode $mode"
    ok "8  player.key: mode 600 (on the PC: its access list is checked instead)"
else
    acl=$("$on" "\$a = Get-Acl '$far/keys/player.key'; \$me = [Security.Principal.WindowsIdentity]::GetCurrent().Name; \$r = @(\$a.Access); if (\$a.AreAccessRulesProtected -and \$r.Count -eq 1 -and \$r[0].IdentityReference.Value -eq \$me) { 'private' } else { 'open'; \$a.Access | Format-Table -AutoSize | Out-String }") || fail "cannot read the access list"
    [ "$(printf '%s' "$acl" | tr -d '\r' | head -1)" = private ] || fail "player.key on the PC is not private: $acl"
    ok "8  player.key on the PC: that user alone, nothing inherited"
fi

sleep 3  # a snapshot with the guest in it
call crashing game.call '{"name":"boom"}' >/dev/null 2>&1
for n in $(seq 60); do grep -q 'It goes on' "$here/mac-host.log" && break; sleep 0.5; done
grep -q 'It goes on' "$here/mac-host.log" || fail "the guard did not go on"
until_count 1 lost heard_far || fail "the PC did not hear that the table was lost"
ok "9  the game crashed, the guard went on, the guest heard 'lost'"

up call crashing || fail "the host does not answer after the crash"
sleep 1
far_call net.join "$(join_args "$at" "$code" PC)" >/dev/null || fail "net.join after the crash"
until_count 2 joined heard_far || fail "not let in after the crash: $(heard_far)"
for n in $(seq 40); do call crashing ui.tree | grep -q 'PC is back\|Guest is back' && break; sleep 0.5; done
call crashing ui.tree | grep -q ' is back' || fail "the game does not know the guest again: $(call crashing ui.tree | head -c 600)"
ok "10 the same code, and the game knows who came back"
call crashing capture '{"width":960,"height":540,"name":"host-after-the-crash"}' >/dev/null 2>&1
pkill -TERM -f -- "--project $here/crashing" 2>/dev/null
wait "$guard" 2>/dev/null

[ $local = 1 ] && echo "PASSED on this Mac alone: says nothing about two computers." || echo "PASSED between the two computers."
echo "Logs and pictures: $here"
