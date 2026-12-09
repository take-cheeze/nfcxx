#!/usr/bin/env bash
# Speed of nfcast-rb's interpreter (docs/notes/nfcast-rb.md, "Speed"): runs tests/nfcast-rb/bench/*.rb interpreted
# (NFCAST_RB_TIER=off), best of RUNS (default 3) wall-clock seconds, next to mruby's VM. Indicative only; nothing asserts on
# a time. Not part of CI. Each program's output must be mruby's.
#   bundle exec tests/nfcast-rb/bench.sh [PROGRAM.rb...]
#   RUNS=n            runs per program
#   NFCAST_RB=PATH    the host to time (default: built by scripts/nfcast-rb-build.rb into a temporary directory)
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
MRBC=${MRBC:-$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb}
export MRBC_FALLBACK=${MRBC_FALLBACK:-/nonexistent}
MRUBY=${MRUBY:-$root/build/mruby-tool/bin/mruby}
runs=${RUNS:-3}
work=$(mktemp -d "${TMPDIR:-/tmp}/nfcast-rb-bench.XXXXXX")
trap 'rm -rf "$work"' EXIT
src=$root/tools/mrbbc
c++ -std=c++17 -O1 -I"$src" -o "$work/lower" "$src/mrb_rite.cpp" "$src/mrb_lower.cpp" "$src/mrbbc_lower_main.cpp" || exit 1
X=${NFCAST_RB:-}
if [ -z "$X" ]; then
  X=$work/nfcast-rb
  ruby "$root/scripts/nfcast-rb-build.rb" "$X" > /dev/null || exit 1
fi
best() { # best RUNS wall-clock times of a command (output discarded), in seconds
  local b=999999 t i s
  for i in $(seq 1 "$runs"); do
    s=$(date +%s.%N)
    "$@" > /dev/null 2>&1
    t=$(echo "$(date +%s.%N) - $s" | bc -l)
    if (( $(echo "$t < $b" | bc -l) )); then b=$t; fi
  done
  printf '%.3f' "$b"
}
progs=("$@")
[ ${#progs[@]} = 0 ] && progs=("$root"/tests/nfcast-rb/bench/*.rb)
printf '%-10s %12s %8s %8s\n' program nfcast-rb mruby ratio
for rb in "${progs[@]}"; do
  name=$(basename "$rb" .rb)
  "$MRBC" -o "$work/$name.rite" "$rb" > /dev/null 2>&1 && "$work/lower" --value=8 --pointer=8 "$work/$name.rite" > "$work/$name.ir" 2> /dev/null ||
    { echo "$name: lowering failed"; continue; }
  want=$("$MRUBY" "$rb" 2>&1)
  got=$(NFCAST_RB_TIER=off "$X" "$work/$name.ir" 2>&1)
  [ "$got" = "$want" ] || echo "WARNING: $name prints [$got], mruby [$want]"
  ti=$(NFCAST_RB_TIER=off best "$X" "$work/$name.ir")
  tm=$(best "$MRUBY" "$rb")
  printf '%-10s %12s %8s %7.1fx\n' "$name" "$ti" "$tm" "$(echo "$ti / $tm" | bc -l)"
done
