#!/usr/bin/env bash
# The vectorizer's options in both drivers (docs/notes/pathb-cg.md, "Options"): -mavx2 and the -march= names that have it,
# -mno-avx2, -mprefer-vector-width=128, -fno-math-errno, -fno-builtin and -fopt-info-vec*. The loops of options.c are compiled each way, and
# where the processor has AVX2 the program checks them against loops that are not vectorized. amd64 Linux only.
cd "$(dirname "$0")/../.." || exit 1
if [ "$(uname -sm)" != "Linux x86_64" ]; then echo "tests/vectorize/options.sh: skipped (amd64 Linux only)"; exit 0; fi
top=$(mktemp -d); trap 'rm -rf "$top"' EXIT
jobs=${JOBS:-$(nproc)}
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=none
src=tests/vectorize/options.c
native=n; grep -qw avx2 /proc/cpuinfo && native=y
cp "$src" "$top/options.cpp"
# is DRIVER YMM SQRT OPTIONS...: are there 32-byte registers in the code (y, n), and is sqrtf an instruction for several lanes (y) or a call (n)?
is() {
  local cc=$1 ymm=$2 sq=$3 in=$src y=n q=n; shift 3
  [ "$cc" = nfcc ] || in=$top/options.cpp
  "./$cc" -O2 "$@" -c "$in" -o "$tmp/o.o" 2> "$tmp/log" || { echo "FAIL $cc $*: does not compile"; head -5 "$tmp/log"; return; }
  objdump -d "$tmp/o.o" > "$tmp/o.d"
  grep -q ymm "$tmp/o.d" && y=y
  grep -q 'sqrtps' "$tmp/o.d" && q=y
  if [ "$y$q" != "$ymm$sq" ]; then echo "FAIL $cc $*: 32-byte vectors $y, not $ymm; sqrt of several lanes $q, not $sq"; return; fi
  if [ "$y" = n ] || grep -qw avx2 /proc/cpuinfo; then
    "./$cc" "$tmp/o.o" -lm -o "$tmp/o" 2> "$tmp/log" && "$tmp/o" > "$tmp/out" 2>&1 || { echo "FAIL $cc $*: the program"; cat "$tmp/log" "$tmp/out"; return; }
  fi
  echo "ok   $cc $*"
}
# says DRIVER REGEX NOT OPTIONS...: the report has a line like REGEX and none like NOT
says() {
  local cc=$1 re=$2 not=$3 in=$src; shift 3
  [ "$cc" = nfcc ] || in=$top/options.cpp
  "./$cc" -O2 "$@" -c "$in" -o "$tmp/o.o" 2> "$tmp/log"
  if grep -q "$re" "$tmp/log" && ! grep -q "$not" "$tmp/log"; then echo "ok   $cc $*: report"; else echo "FAIL $cc $*: report"; head -5 "$tmp/log"; fi
}
# one CASE...: a case with a directory of its own, JOBS at a time
n=0
one() {
  while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do wait -n; done
  n=$((n + 1))
  tmp=$top/$n; mkdir "$tmp"
  "$@" > "$tmp/said" &
}
for cc in nfcc nfcxx; do
  one is $cc n n
  one is $cc y n -mavx2
  one is $cc y n -march=haswell
  one is $cc y n -march=x86-64-v3
  one is $cc $native n -march=native
  one is $cc n n -march=nehalem
  one is $cc n n -mno-avx2 -march=haswell
  one is $cc n n -mavx2 -mno-avx2
  one is $cc n n -mavx2 -mprefer-vector-width=128
  one is $cc n n -mavx2 -fno-tree-vectorize
  one is $cc n y -fno-math-errno
  one is $cc n n -fno-math-errno -fmath-errno
  one is $cc n n -fno-math-errno -fno-builtin
  one is $cc n n -fno-math-errno -fno-builtin-sqrtf
  one is $cc y y -mavx2 -fno-math-errno
  one says $cc 'blur.*: line [0-9]*: loop vectorized: 16 elements in 32 bytes' 'not vectorized' -g -mavx2 -fopt-info-vec
  one says $cc 'root.*: loop not vectorized: a call (of sqrt' 'loop vectorized' -fopt-info-vec-missed
  one says $cc 'root.*: loop not vectorized: a call (of sqrt' 'nothing' -fopt-info-vec-all
done
wait
for ((i = 1; i <= n; i++)); do cat "$top/$i/said"; done > "$top/all"
cat "$top/all"
[ "$(grep -c '^ok' "$top/all")" = "$n" ]
