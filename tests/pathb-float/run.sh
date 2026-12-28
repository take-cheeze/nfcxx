#!/usr/bin/env bash
# Floating point results that have to be gcc's on Path B: each program here is built by g++ and by nfcxx, and the outputs
# are compared. complex.cpp: complex arithmetic (be/nfcxx_c99_complex.c, be/nfcxx_complex_lower.h). narrow.cpp: the 16-bit
# types (be/nfcxx_ldrt.c, the bit_cast of scripts/setup-pathb.sh).
#   tests/pathb-float/run.sh
set -u
cd "$(dirname "$0")/../.." || exit 2
t=tests/pathb-float
[ -x build/pathb/cmake/bin/cpfe ] || { echo "pathb-float: no Path B harness (scripts/setup-pathb.sh)" >&2; exit 2; }
w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
unset NFCXX_BACKEND

pass=0 fail=0
for src in "$t"/*.cpp; do
  name=$(basename "$src" .cpp)
  g++ -O2 -w "$src" -o "$w/$name.gcc" && "$w/$name.gcc" > "$w/$name.want" ||
    { echo "FAIL $name: g++"; fail=$((fail + 1)); continue; }
  for o in -O0 -O2; do
    if ! ./nfcxx --backend=pathb $o -w "$src" -o "$w/$name" > "$w/$name.log" 2>&1; then
      echo "FAIL $name $o: build: $(tail -3 "$w/$name.log")"; fail=$((fail + 1))
    elif ! "$w/$name" > "$w/$name.got" 2>&1; then echo "FAIL $name $o: exit status"; fail=$((fail + 1))
    elif ! diff "$w/$name.want" "$w/$name.got" > "$w/$name.diff"; then
      echo "FAIL $name $o: $(head -6 "$w/$name.diff")"; fail=$((fail + 1))
    else echo "ok $name $o"; pass=$((pass + 1)); fi
  done
done
echo "pass $pass fail $fail"
[ "$fail" = 0 ]
