#!/usr/bin/env bash
# The instructions that kernels of tests/pathb-jit/host/kernels.ssa run (callgrind's count of one call, compiling not counted: wall time on a shared
# machine moves too much), in the ways that docs/notes/pathb-jit.md, "After the link", compares. Not a test: it prints a table.
#   tests/pathb-jit/bench.sh [KERNEL ARG]...
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/pathb-jit/arch.sh"
command -v valgrind > /dev/null || { echo "bench.sh: no valgrind" >&2; exit 2; }
$CXX -std=c++17 -O1 -g -I "$root/tools/pathb-jit" -o "$tmp/bench" "$root/tests/pathb-jit/host/bench.cpp" "$jit/libpathb-jit.a" -rdynamic -ldl -lpthread || exit 2
[ $# -gt 0 ] || set -- kfib 27 kdot 500 kmatmul 5 kcollatz 20 kinl 200 kind 200
count() {   # KERNEL ARG MODE...
  valgrind --tool=callgrind --toggle-collect='measured*' --callgrind-out-file="$tmp/cg" "$tmp/bench" "$root/tests/pathb-jit/host/kernels.ssa" "$@" 2>&1 |
    awk '/Collected/ { printf "%.2f", $4 / 1e6 }'
}
modes=("" "export" "export slots" "profile" "profile loops" "profile loops sites")
printf '%-14s' kernel; for m in "${modes[@]}"; do printf "%20s" "${m:-as it is}"; done; echo
while [ $# -ge 2 ]; do
  printf '%-14s' "$1($2)"
  for m in "${modes[@]}"; do
    # shellcheck disable=SC2086
    printf "%20s" "$(count "$1" "$2" $m)"
  done
  echo
  shift 2
done
