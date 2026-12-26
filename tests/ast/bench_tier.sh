#!/usr/bin/env bash
# Times the programs of tests/ast/bench with the tier off and on (docs/notes/ast.md, "Speed"). Not run by CI: the numbers are
# indicative, nothing asserts on them. The output of every run is compared with the tier-off output.
#   tests/ast/bench_tier.sh [PROGRAM...]       (default: every program)    NFCXX_BACKEND=gcc|qbe  (default: both)
# Per program and back end, in seconds of wall time: the interpreter alone (best of three), the tier with an empty cache (one run: the
# time the driver needs is in the figure), and the tier with the cache warm (best of three: a shared object is loaded, as on any run
# of a program after the first). The tier compiles each function at its first call here (NFCAST_TIER_THRESHOLD=1).
#   BENCH_JIT=1   a fourth column: the machine-code tier alone (`--jit` with the C tier's loops and the tier-up off, at the default
#                 thresholds, so a function is not compiled as a whole unless it is called 2000 times), best of three
#   NFCAST_BIND=1 (or any other variable of the engine) is passed through: tests/ast/bench/mathbind.lua is written for it
cd "$(dirname "$0")/../.."
backends=${NFCXX_BACKEND:-"gcc"}
if [ -z "${NFCXX_BACKEND:-}" ] && [ "$(uname -s)" = Linux ]; then
  case $(uname -m) in x86_64|aarch64|arm64) backends="pathb gcc" ;; esac   # Path B is the default on Linux x86-64 and arm64
fi
progs=("$@"); [ ${#progs[@]} -gt 0 ] || progs=(tests/ast/bench/*.lua)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
srcs=(lib/ast/nfcast_core.cpp lib/ast/nfcast_ops.cpp lib/ast/nfcast_parse.cpp lib/ast/nfcast_nodes.cpp lib/ast/nfcast_lib.cpp lib/ast/nfcast_tier.cpp lib/ast/nfcast_jit.cpp lib/ast/nfcast_jitprof.cpp lib/ast/nfcast_bytecode.cpp tools/lua54bc/lua54_chunk.cpp tests/ast/driver.cpp)
# t SECONDS-VAR COMMAND...: runs the command once, its output to $tmp/out, and sets the variable to the wall time
t() { local var=$1; shift; local s=$(date +%s.%N); "$@" > "$tmp/out" 2>/dev/null; local e=$(date +%s.%N); printf -v "$var" '%.2f' "$(echo "$e - $s" | bc)"; }
# best VAR COMMAND...: the least of three runs
best() { local var=$1; shift; local b=; for _ in 1 2 3; do t x "$@"; if [ -z "$b" ] || [ "$(echo "$x < $b" | bc)" = 1 ]; then b=$x; fi; done; printf -v "$var" '%s' "$b"; }
export NFCXX="$PWD/nfcxx"
for be in $backends; do
  NFCXX_BACKEND=$be ./nfcxx -O2 -I lib/ast "${srcs[@]}" -o "$tmp/driver-$be" || exit 1
  echo "back end $be: seconds (interpreter | tier, cold cache | tier, warm cache${BENCH_JIT:+ | JIT alone})"
  for p in "${progs[@]}"; do
    name=$(basename "$p" .lua)
    best off env NFCAST_TIER=0 "$tmp/driver-$be" "$p"; cp "$tmp/out" "$tmp/ref"
    rm -rf "$tmp/cache"
    t cold env NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1 NFCAST_TIER_CACHE="$tmp/cache" NFCXX_BACKEND=$be "$tmp/driver-$be" "$p"; cmp -s "$tmp/out" "$tmp/ref" || echo "DIFFERENT OUTPUT (cold)"
    best warm env NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1 NFCAST_TIER_CACHE="$tmp/cache" NFCXX_BACKEND=$be "$tmp/driver-$be" "$p"; cmp -s "$tmp/out" "$tmp/ref" || echo "DIFFERENT OUTPUT (warm)"
    jitcol=
    if [ -n "${BENCH_JIT:-}" ]; then
      best jt env NFCAST_TIER=sync NFCAST_TIER_OSR=0 NFCAST_JIT_TIERUP=0 NFCAST_TIER_CACHE="$tmp/cache" NFCXX_BACKEND=$be "$tmp/driver-$be" --jit "$p"; cmp -s "$tmp/out" "$tmp/ref" || echo "DIFFERENT OUTPUT (jit)"
      jitcol=$(printf ' | %6s' "$jt")
    fi
    printf '  %-10s %6s | %6s | %6s%s\n' "$name" "$off" "$cold" "$warm" "$jitcol"
  done
done
