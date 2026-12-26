#!/bin/bash
# Keeps heavy commands (full builds, GPU benchmarks, captures) out of each other's way on this machine.
# Usage: tools/heavy.sh <command> [args...]     tools/heavy.sh --report [minutes]: who waited and who worked, by command
# tools/heavy.sh --help: this text. It queues nothing.
# AETHER_HEAVY_FIRST=1 passes the queue: only for tools/cleancheck.sh and for what the lead names, or it helps nobody.
# AETHER_HEAVY_LAST=1 lets everybody else go ahead, for up to half an hour: for work that the version under way does not need.
# What may run side by side: one AETHER_HEAVY_KIND=build, which only compiles, and two AETHER_HEAVY_KIND=results, which use the GPU
# for results that no other load can change. Whatever takes a time, or needs much memory, says nothing and runs alone.
# A turn ends after 300 s with all it has started, or everybody would wait for what hangs. AETHER_HEAVY_LIMIT=<seconds> asks for more.
case "${1:-}" in -h|--help) awk 'NR > 1 && !/^#/ { exit } NR > 1 { sub(/^# ?/, ""); print }' "$0"; exit;; esac
locks="${TMPDIR:-/tmp}/aether-heavy"; log="$locks.log"
if [ "${1:-}" = --report ]; then
  awk -F'\t' -v since="$(($(date +%s) - ${2:-30} * 60))" '$1 >= since { n[$4]++; w[$4] += $2; h[$4] += $3; busy += $3; if ($2 > most) most = $2 }
    END { for (c in n) printf "%6d s held %6d s waited %4d runs  %s\n", h[c], w[c], n[c], c | "sort -rn | head -25"; close("sort -rn | head -25"); printf "held in total: %d s, longest wait %d s\n", busy, most }' "$log"
  exit
fi
[ $# -gt 0 ] || { echo "usage: tools/heavy.sh <command> [args...]" >&2; exit 64; }
# Beside every run, tools/memwatch.cpp says how much memory the CPU moved: much of it slows the GPU, so such timings do not count.
export AETHER_HEAVY_LIMIT="${AETHER_HEAVY_LIMIT:-300}" AETHER_HEAVY_ASKED="$(date +%s)" AETHER_HEAVY_LOG="$log" AETHER_HEAVY_WATCH="$(cd "$(dirname "$0")" && pwd)/memwatch.cpp"
kind=${AETHER_HEAVY_KIND:-alone}; unset AETHER_HEAVY_KIND
case "$kind" in build|results|alone) ;; *) echo "AETHER_HEAVY_KIND is build, results or nothing, not $kind" >&2; exit 64;; esac
passes=${AETHER_HEAVY_FIRST:+first}; [ -z "${AETHER_HEAVY_LAST:-}" ] || passes=last; unset AETHER_HEAVY_FIRST AETHER_HEAVY_LAST
# Sleeps for the limit, then ends all that the shell given has started, itself and the memory watcher left out.
export AETHER_HEAVY_GUARD='my ($shell, $limit, $beside) = @ARGV; sleep $limit; $SIG{TERM} = "IGNORE"; my %below;
  for (split /\n/, `ps -axo pid=,ppid=`) { my ($p, $q) = split; push @{$below{$q}}, $p }
  my @all = grep { $_ != $$ && $_ != $beside } @{$below{$shell} || []};
  for (my $i = 0; $i < @all; $i++) { push @all, @{$below{$all[$i]} || []} }
  print STDERR "tools/heavy.sh: over the limit of $limit s, ended\n"; kill "TERM", @all; sleep 3; kill "KILL", @all; exit 9'
exec /usr/bin/perl "$(cd "$(dirname "$0")" && pwd)/heavy_lane.pl" "$locks" "$kind" "$passes" /bin/bash -c '
  asked=$AETHER_HEAVY_ASKED log=$AETHER_HEAVY_LOG source=$AETHER_HEAVY_WATCH limit=$AETHER_HEAVY_LIMIT; unset AETHER_HEAVY_LIMIT AETHER_HEAVY_ASKED AETHER_HEAVY_LOG AETHER_HEAVY_WATCH
  watch="${log%/*}/aether-memwatch" beside=
  [ "$watch" -nt "$source" ] || { xcrun clang++ -std=c++23 -O2 "$source" -framework CoreFoundation -framework IOKit -o "$watch.new" && mv "$watch.new" "$watch"; } > /dev/null 2>&1
  begun=$(date +%s)
  [ -x "$watch" ] && { "$watch" --beside & beside=$!; }
  perl -e "$AETHER_HEAVY_GUARD" $$ "$limit" "${beside:-0}" & guard=$!; unset AETHER_HEAVY_GUARD
  "$@"; code=$?
  { kill -TERM "$guard"; wait "$guard"; } 2> /dev/null
  [ $? = 9 ] && what="ENDED AFTER $limit s: "
  [ -z "$beside" ] || { kill -TERM "$beside"; wait "$beside"; } 2> /dev/null
  what="${what:-}$(printf "%s " "$@" | tr "\t\n" "  " | sed -E "s#/private/tmp/[^ ]*/scratchpad#S#g")"
  printf "%s\t%s\t%s\t%s\n" "$(date +%s)" $((begun - asked)) $(($(date +%s) - begun)) "${what:0:110}" >> "$log"; exit $code' heavy "$@"
