#!/usr/bin/env bash
# The call stack capture of lib/backtrace (docs/notes/fast-backtrace.md): the frame pointer walk gives the unwinder's return
# addresses for every frame of the program, in C++ and in C. Path B as it is (QBE sets up the frame pointers), the gcc backend
# with -fno-omit-frame-pointer, which the driver must pass on; -fno-optimize-sibling-calls keeps the callers that tail calls
# leave out; and a program Path B does not build keeps its frame pointers when gcc builds it instead.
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
  # tail calls: which callers are seen (tail.c), in C and in C++; the last of the two options wins, as with gcc
  echo "#include \"$PWD/tests/backtrace/tail.c\"" > "$tmp/tail.cpp"
  tail_case() {  # tail_case WANT OPTION...
    local want=$1 drv src got; shift
    for src in tests/backtrace/tail.c "$tmp/tail.cpp"; do
      drv=./nfcxx; [ "${src##*.}" = c ] && drv=./nfcc
      rm -f "$tmp/tail"
      NFCXX_BACKEND=$be $drv ${fp[@]+"${fp[@]}"} "$@" "$src" -o "$tmp/tail" -lpthread > "$tmp/log" 2>&1
      got=$("$tmp/tail" 2>&1)
      if [ "$got" = "fast $want exact $want" ]; then echo "ok    $be ${src##*/} $*"
      else echo "FAIL  $be ${src##*/} $*: want $want frames, got: $got"; head -20 "$tmp/log"; fail=1; fi
    done
  }
  tail_case 4 -fno-optimize-sibling-calls
  tail_case 4 -foptimize-sibling-calls -fno-optimize-sibling-calls
  if [ "$be" = gcc ] || [ "$(uname -s)-$(uname -m)" = Linux-x86_64 ]; then   # (QBE makes tail calls on x86-64 only)
    tail_case 2
    tail_case 2 -fno-optimize-sibling-calls -foptimize-sibling-calls
  fi
done
# a function Path B refuses (an external call that passes a vector, as in tests/nfcc/run.sh): gcc builds the program, with no
# option for the frame pointers here
refused='typedef int v4 __attribute__((vector_size(16)));
extern v4 ext(v4) __attribute__((weak));
v4 refused(v4 a) { return ext(a); }'
fell_back() {  # fell_back NAME PROGRAM: the log says that gcc built it, and the program's check passes
  if grep -q 'did not build\|Path B refused' "$tmp/log" "$tmp/used" 2>/dev/null && "$2" >> "$tmp/log" 2>&1; then echo "ok    $1"
  else echo "FAIL  $1"; head -20 "$tmp/log"; fail=1; fi
}
case "$backends" in *pathb*)
  if [ "${1:-}" != bench ]; then
    printf '%s\n#include "%s"\n' "$refused" "$PWD/tests/backtrace/walk.cpp" > "$tmp/fb.cpp"
    ./nfcxx "$tmp/fb.cpp" -o "$tmp/fb" -lpthread > "$tmp/log" 2>&1
    fell_back "nfcxx's fallback to gcc" "$tmp/fb"
    printf '%s\n#include "%s"\n' "$refused" "$PWD/tests/backtrace/plain.c" > "$tmp/fc.c"
    NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=gcc NFCXX_PATHB_LOG="$tmp/used" ./nfcc "$tmp/fc.c" -o "$tmp/fc" -lpthread > "$tmp/log" 2>&1
    fell_back "nfcc's fallback to gcc" "$tmp/fc"
  fi ;;
esac
exit $fail
