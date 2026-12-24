#!/usr/bin/env bash
# The call stack capture of lib/backtrace (docs/notes/fast-backtrace.md): the frame pointer walk gives the unwinder's return
# addresses for every frame of the program, in C++ and in C. Path B as it is (QBE sets up the frame pointers), the gcc backend
# with -fno-omit-frame-pointer, which the driver must pass on.
#   tests/backtrace/run.sh          both backends; NFCXX_BACKEND=pathb|gcc for one
#   tests/backtrace/run.sh bench    ns per capture (bench.cpp), not checked
set -u
cd "$(dirname "$0")/../.." || exit 1
backends=${NFCXX_BACKEND:-"pathb gcc"}
unset NFCXX_BACKEND
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
fail=0
for be in $backends; do
  fp=(); [ "$be" = gcc ] && fp=(-fno-omit-frame-pointer)
  if [ "${1:-}" = bench ]; then
    echo "$be:"; NFCXX_BACKEND=$be ./nfcxx ${fp[@]+"${fp[@]}"} tests/backtrace/bench.cpp -o "$tmp/bench" && "$tmp/bench" || fail=1
    continue
  fi
  for t in walk.cpp plain.c; do
    drv=./nfcxx; [ "$t" = plain.c ] && drv=./nfcc
    if NFCXX_BACKEND=$be $drv ${fp[@]+"${fp[@]}"} "tests/backtrace/$t" -o "$tmp/t" -lpthread > "$tmp/log" 2>&1 && "$tmp/t" > "$tmp/log" 2>&1; then
      echo "ok    $be $t"
    else
      echo "FAIL  $be $t"; head -20 "$tmp/log"; fail=1
    fi
  done
done
exit $fail
