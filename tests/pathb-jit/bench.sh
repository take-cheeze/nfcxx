#!/usr/bin/env bash
# The instructions that kernels of tests/pathb-jit/host/kernels.ssa run (callgrind's count of one call, compiling not counted: wall time on a shared
# machine moves too much), in the ways that docs/notes/pathb-jit.md, "After the link", compares. Not a test: it prints a table.
#   tests/pathb-jit/bench.sh [--time] [KERNEL ARG]...     --time: ms instead (the second best of 5 runs, each the fastest of 15 calls), without valgrind
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/pathb-jit/arch.sh"
timed=
[ "${1:-}" != --time ] || { timed=1; shift; }
[ -n "$timed" ] || command -v valgrind > /dev/null || { echo "bench.sh: no valgrind" >&2; exit 2; }
$CXX -std=c++17 -O1 -g -I "$root/tools/pathb-jit" -o "$tmp/bench" "$root/tests/pathb-jit/host/bench.cpp" "$jit/libpathb-jit.a" -rdynamic -ldl -lpthread || exit 2
[ $# -gt 0 ] || set -- kfib 27 kdot 500 kmatmul 5 kcollatz 20 kinl 200 kind 200
count() {   # KERNEL ARG MODE...
  if [ -n "$timed" ]; then
    for _ in 1 2 3 4 5; do "$tmp/bench" "$root/tests/pathb-jit/host/kernels.ssa" "$@" time 2> /dev/null; done | sort -n | sed -n 2p
    return
  fi
  valgrind --tool=callgrind --toggle-collect='measured*' --callgrind-out-file="$tmp/cg" "$tmp/bench" "$root/tests/pathb-jit/host/kernels.ssa" "$@" 2>&1 |
    awk '/Collected/ { printf "%.2f", $4 / 1e6 }'
}
# (tier: the functions that got hot are compiled again, without counts; N: with functions of up to N instructions inlined. osr: the counts with their
# test in loops, pathb_jit_osr. auto: pathb_jit_auto; its first call has all of the compiling in it)
modes=("" "export" "export slots" "profile" "profile loops" "profile loops sites" "export slots profile loops sites tier 0" "export slots profile loops sites tier 24" "profile loops sites osr 24" "auto 0" "auto 0 first" "auto 1 first" "first")
heads=("as it is" "export" "export slots" "profile" "+ loops" "+ sites" "tier 0" "tier 24" "osr counts" "auto" "auto, first" "thread, first" "plain, first")
printf '%-14s' kernel; for m in "${heads[@]}"; do printf "%14s" "$m"; done; echo
while [ $# -ge 2 ]; do
  printf '%-14s' "$1($2)"
  for m in "${modes[@]}"; do
    # shellcheck disable=SC2086
    printf "%14s" "$(count "$1" "$2" $m)"
  done
  echo
  shift 2
done
