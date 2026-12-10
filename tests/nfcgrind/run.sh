#!/usr/bin/env bash
# Tests nfcgrind (tools/prof/nfcgrind.c, docs/notes/nfcgrind.md): callgrind-style instruction counts per function and per
# source line from the debug info of a program, by single-stepping it under ptrace.
#
# Without valgrind it checks the output's form, the call counts (recursion, threads, a signal handler, a C++ exception that
# unwinds three frames), --collect-from, --dump-instr, --annotate and the exit status. With valgrind it also compares the
# self Ir of the program's own functions and of each line of its source with callgrind's (--skip-plt=no: nfcgrind keeps
# PLT entries as functions of their own), for a gcc -g build and, when Path B is built, an ./nfcxx -g build.
# About 15 s here (one run counts the dynamic loader's start-up at some 17,000 instructions a second; the others start at main).
set -eu
cd "$(dirname "$0")/../.."
out=build/nfcgrind
mkdir -p "$out"
cc=${CC:-gcc}
cxx=${CXX:-g++}
$cc -std=c11 -O2 -Wall -Wextra -Werror tools/prof/nfcgrind.c -lstdc++ -o "$out/nfcgrind"
ng="$out/nfcgrind"
chk="python3 tests/nfcgrind/check.py"
have_vg=0
command -v valgrind >/dev/null 2>&1 && have_vg=1

$cc -g -O1 -pthread tests/nfcgrind/prog.c -o "$out/prog"
$cxx -g -O1 tests/nfcgrind/eh.cpp -o "$out/eh"

# A whole run, from the loader's first instruction: the program's output and exit status come through, the file is
# well formed, and the call counts are exact.
set +e
env -i "$ng" -o "$out/full.out" "$out/prog" > "$out/full.stdout" 2> "$out/full.stderr"
st=$?
set -e
test "$st" = 3
grep -qx "328405 1" "$out/full.stdout"
grep -q "instructions, written to $out/full.out" "$out/full.stderr"
$chk summary "$out/full.out" > /dev/null
$chk calls "$out/full.out" main fib 1
$chk calls "$out/full.out" fib fib 176
$chk calls "$out/full.out" main sum_squares 1

# From main on, with two threads: the program's own functions count the same as in the whole run.
"$ng" --collect-from=main -o "$out/main.out" "$out/prog" threads > "$out/main.stdout" 2> /dev/null || test $? = 3
grep -qx "411755 1" "$out/main.stdout"
$chk summary "$out/main.out" > /dev/null
$chk calls "$out/main.out" worker sum_squares 2
$chk calls "$out/main.out" main sum_squares 1
for fn in fib on_usr1; do
  test "$($chk fn "$out/full.out" $fn)" = "$($chk fn "$out/main.out" $fn)"
done
test "$($chk fn "$out/main.out" fib)" -gt 0
test "$($chk fn "$out/main.out" sum_squares)" -gt "$($chk fn "$out/full.out" sum_squares)" # the workers' calls too
# a call through the PLT is a call of the function it jumps to (and of the PLT entry's own instructions inside it)
$chk calls "$out/main.out" main pthread_create 2

# --dump-instr: positions "instr line"; the same counts per function
"$ng" --collect-from=main --dump-instr -o "$out/instr.out" "$out/prog" > /dev/null 2>&1 || test $? = 3
grep -q "^positions: instr line" "$out/instr.out"
$chk summary "$out/instr.out" > /dev/null
test "$($chk fn "$out/instr.out" fib)" = "$($chk fn "$out/main.out" fib)"

# --annotate: the source of fib with a count on each of its lines
"$ng" --collect-from=main --annotate -o "$out/ann.out" "$out/prog" > /dev/null 2> "$out/ann.txt" || test $? = 3
grep -E "^ +[0-9]+  +return fib\(n - 1\) \+ fib\(n - 2\);" "$out/ann.txt" > /dev/null
grep -E "^ +[0-9]+ +[0-9.]+%  .*prog.c:1[01]$" "$out/ann.txt" > /dev/null

# C++: names are demangled, and the exception thrown by leaf(7) drops the frames of leaf, mid and top
"$ng" --collect-from=main -o "$out/eh.out" "$out/eh" > "$out/eh.stdout" 2> /dev/null
grep -qx "94 1" "$out/eh.stdout"
$chk calls "$out/eh.out" main "top(int)" 10
$chk calls "$out/eh.out" "mid(int)" "leaf(int)" 10
$chk calls "$out/eh.out" "leaf(int)" "__cxa_throw" 1

# no such function; no program
if "$ng" --collect-from=no_such_function "$out/prog" > /dev/null 2>&1; then exit 1; fi
if "$ng" "$out/no_such_program" > /dev/null 2>&1; then exit 1; fi

if command -v callgrind_annotate >/dev/null 2>&1; then
  callgrind_annotate "$out/main.out" | grep -q "PROGRAM TOTALS"
  callgrind_annotate "$out/instr.out" | grep -q "PROGRAM TOTALS"
fi

compare() { # BINARY SRC ARGS -- FUNCTIONS
  local bin=$1 src=$2 args=$3
  shift 4
  "$ng" --collect-from=main -o "$bin.ng" "$bin" $args > /dev/null 2>&1 || true
  valgrind --tool=callgrind --skip-plt=no --callgrind-out-file="$bin.vg" "$bin" $args > /dev/null 2>&1 || true
  $chk compare "$src" "$bin.ng" "$bin.vg" "$@" > "$bin.cmp" || { cat "$bin.cmp"; exit 1; }
  echo "  callgrind agrees: $bin ($(grep -c '^  ok' "$bin.cmp") functions and lines)"
}
if [ "$have_vg" = 1 ]; then
  compare "$out/prog" prog.c threads -- fib sum_squares on_usr1 worker main
  compare "$out/eh" eh.cpp "" -- "leaf(int)" "mid(int)" "top(int)" main
  if ./nfcxx -g -pthread tests/nfcgrind/prog.c -o "$out/prog_pb" > "$out/prog_pb.log" 2>&1 && ! grep -q "gcc backend" "$out/prog_pb.log"; then
    compare "$out/prog_pb" prog.c threads -- fib sum_squares on_usr1 worker main
  else
    echo "  SKIP Path B: ./nfcxx -g did not build prog.c through Path B (scripts/setup-pathb.sh)"
  fi
else
  echo "  SKIP the comparison with callgrind: no valgrind"
fi
echo "PASS tests/nfcgrind"
