#!/usr/bin/env bash
# Tests --profile-ir (docs/notes/profile-ir.md): Path B writes block counters into each unit's assembly
# (scripts/pathb-ircount.rb) and lib/prof/nfcxx_ir.c writes Ir per source line in callgrind's format at exit, when
# NFCXX_PROFILE_IR names a file at start-up.
#
# The counts are checked against nfcgrind (tools/prof/nfcgrind.c) single-stepping an uninstrumented ./nfcxx -g build of the
# same source, and against callgrind when valgrind is installed: the program's functions and lines must agree exactly, but
# for the lines where a fall-through runs the assembler's alignment padding before a loop (.p2align: callgrind and nfcgrind
# count those nops, the counters count source instructions only). Every counter mode must give the same counts. Needs ./nfcxx
# with Path B (scripts/setup-pathb.sh). About 30 s here.
set -eu
cd "$(dirname "$0")/../.."
out=build/profile-ir
mkdir -p "$out"
chk="python3 tests/nfcgrind/check.py"
${CC:-gcc} -std=c11 -O2 -Wall -Wextra -Werror tools/prof/nfcgrind.c -lstdc++ -o "$out/nfcgrind"
have_vg=0
command -v valgrind >/dev/null 2>&1 && have_vg=1

build() { # OUT ARGS...: an ./nfcxx build that must not fall back to the gcc backend
  local o=$1
  shift
  ./nfcxx "$@" -o "$o" > "$o.log" 2>&1 || { cat "$o.log"; exit 1; }
  if grep -q "gcc backend" "$o.log"; then cat "$o.log"; exit 1; fi
}
reference() { # BINARY ARGS...: nfcgrind's counts of an uninstrumented -g build, and callgrind's
  local b=$1
  shift
  "$out/nfcgrind" --collect-from=main -o "$b.ng" "$b" "$@" > /dev/null 2>&1 || true
  if [ "$have_vg" = 1 ]; then
    valgrind --tool=callgrind --skip-plt=no --callgrind-out-file="$b.vg" "$b" "$@" > /dev/null 2>&1 || true
  fi
}
agree() { # PROFILE REFERENCE-BINARY SRC SKIP-LINES FUNCTIONS...
  local p=$1 b=$2 src=$3 skip=$4
  shift 4
  local opts=()
  for l in $skip; do opts+=("--skip-line=$l"); done
  $chk compare "${opts[@]}" "$src" "$p" "$b.ng" "$@" > "$p.ng.cmp" || { cat "$p.ng.cmp"; exit 1; }
  if [ "$have_vg" = 1 ]; then
    $chk compare "${opts[@]}" "$src" "$p" "$b.vg" "$@" > "$p.vg.cmp" || { cat "$p.vg.cmp"; exit 1; }
  fi
}

# the rewriter alone: a block that starts with a jump on the flags of the block before leaves its function uncounted
ruby scripts/pathb-ircount.rb tests/profile-ir/flags.s "$out/flags.s" 2> "$out/flags.err"
grep -q "reads_flags: a block starts with jg, which reads the flags; the function is not counted" "$out/flags.err"
! grep -q "nfcxx_ir_cnt" "$out/flags.s"
cc -c "$out/flags.s" -o "$out/flags.o"

# C: recursion, a loop, a signal handler, threads
build "$out/prog_g" -g -pthread tests/nfcgrind/prog.c
reference "$out/prog_g"
build "$out/prog" --profile-ir -pthread tests/nfcgrind/prog.c
# off at start-up: no file, the program's own output and status
rm -f "$out"/prog.*.cg
set +e
env -u NFCXX_PROFILE_IR "$out/prog" > "$out/off.stdout"
st=$?
set -e
test "$st" = 3
grep -qx "328405 1" "$out/off.stdout"
test -z "$(ls "$out"/prog.*.cg 2> /dev/null)"
# on: %p is the process id
NFCXX_PROFILE_IR="$PWD/$out/prog.%p.cg" "$out/prog" > /dev/null || test $? = 3
p=$(ls "$out"/prog.*.cg)
test "$(echo "$p" | wc -l)" = 1
$chk summary "$p" > /dev/null
$chk calls "$p" main fib 1
$chk calls "$p" fib fib 176
$chk calls "$p" main sum_squares 1
agree "$p" "$out/prog_g" prog.c 16 fib on_usr1 main
echo "  --profile-ir (clone): prog.c agrees with nfcgrind$([ "$have_vg" = 1 ] && echo " and callgrind")"
# the other modes count the same
for m in always cold gated; do
  build "$out/prog_$m" --profile-ir=$m -pthread tests/nfcgrind/prog.c
  NFCXX_PROFILE_IR="$PWD/$out/prog_$m.cg" "$out/prog_$m" > /dev/null || test $? = 3
  for fn in fib sum_squares on_usr1 main; do
    test "$($chk fn "$out/prog_$m.cg" $fn)" = "$($chk fn "$p" $fn)"
  done
done
echo "  --profile-ir=always, cold, gated: the same counts"
# threads: the workers' calls are counted (per-thread counters, the default: no update is lost)
NFCXX_PROFILE_IR="$PWD/$out/threads.cg" "$out/prog" threads > "$out/threads.stdout" || test $? = 3
grep -qx "411755 1" "$out/threads.stdout"
$chk calls "$out/threads.cg" worker sum_squares 2
# callgrind's tools read the file; the estimated inclusive cost of main covers fib
if command -v callgrind_annotate > /dev/null 2>&1; then
  callgrind_annotate --inclusive=yes "$p" > "$out/annotate.txt"
  grep -q "PROGRAM TOTALS" "$out/annotate.txt"
  main_incl=$(awk '/:main \[/{gsub(",","",$1); print $1}' "$out/annotate.txt")
  test "$main_incl" -ge "$($chk fn "$p" fib)"
fi

# C++: exceptions unwind through the counted copies (the copy has its own exception table)
build "$out/eh_g" -g tests/nfcgrind/eh.cpp
reference "$out/eh_g"
build "$out/eh" --profile-ir tests/nfcgrind/eh.cpp
NFCXX_PROFILE_IR="$PWD/$out/eh.cg" "$out/eh" > "$out/eh.stdout"
grep -qx "94 1" "$out/eh.stdout"
leaf="_INTERNAL_6_eh_cpp_main::leaf(int)"
mid="_INTERNAL_6_eh_cpp_main::mid(int)"
top="_INTERNAL_6_eh_cpp_main::top(int)"
$chk calls "$out/eh.cg" main "$top" 10
$chk calls "$out/eh.cg" "$mid" "$leaf" 10
# 13, 14 (18 in QBE's code): the padding before main's loop, on the line of the code before it
agree "$out/eh.cg" "$out/eh_g" eh.cpp "13 14 18" "$leaf" "$mid" "$top"
echo "  --profile-ir: eh.cpp agrees with nfcgrind$([ "$have_vg" = 1 ] && echo " and callgrind")"

# bytes loaded and stored (NFCXX_PROFILE_IR_BYTES): kernels whose traffic is known by hand, the same in every mode that counts
for m in clone always cold gated; do
  build "$out/bytes_$m" --profile-ir=$m tests/profile-ir/bytes.c
  NFCXX_PROFILE_IR="$PWD/$out/bytes_$m.cg" NFCXX_PROFILE_IR_BYTES=1 "$out/bytes_$m" > /dev/null
  cg=()
  if [ "$have_vg" = 1 ] && [ "$m" = clone ]; then
    build "$out/bytes_g" -g tests/profile-ir/bytes.c
    valgrind --tool=cachegrind --cache-sim=yes --cachegrind-out-file="$out/bytes.cgr" "$out/bytes_g" > /dev/null 2>&1
    cg=("$out/bytes.cgr")
  fi
  python3 tests/profile-ir/bytes.py tests/profile-ir/bytes.c "$out/bytes_$m.cg" "${cg[@]}" > "$out/bytes_$m.cmp" ||
    { cat "$out/bytes_$m.cmp"; exit 1; }
  $chk summary "$out/bytes_$m.cg" > /dev/null
done
# without the variable the file has Ir alone
NFCXX_PROFILE_IR="$PWD/$out/bytes_off.cg" "$out/bytes_clone" > /dev/null
grep -qx "events: Ir" "$out/bytes_off.cg"
echo "  --profile-ir: bytes loaded and stored$([ "$have_vg" = 1 ] && echo " (agree with cachegrind)")"

# per-thread counters, shared objects, fork (mt.c): 8 threads in one loop count exactly (as callgrind, which runs them one at
# a time); a linked --pic shared object (global counters) and a dlopen'd one closed before exit go to the program's file; the
# forked child writes FILE.PID, counting from the fork
mkdir -p "$out/mtg"
build "$out/libmtlib.so" --backend=pathb --profile-ir -shared -fPIC tests/profile-ir/mtlib.c
build "$out/mtplug.so" --backend=pathb --profile-ir -shared -fPIC tests/profile-ir/mtplug.c
build "$out/mt" --profile-ir -pthread tests/profile-ir/mt.c -L"$out" -lmtlib -Wl,-rpath,"$PWD/$out" -ldl
rm -f "$out"/mt.cg*
NFCXX_PROFILE_IR="$PWD/$out/mt.cg" "$out/mt" "$PWD/$out/mtplug.so" > /dev/null
grep -qx "ob=(1) $PWD/$out/libmtlib.so" "$out/mt.cg"
grep -qx "ob=([0-9]*) $PWD/$out/mt" "$out/mt.cg"
$chk calls "$out/mt.cg" worker __pathb_vst_storel 1600008
$chk calls "$out/mt.cg" worker lib_add 8
test "$($chk fn "$out/mt.cg" plug_twice)" = 21
child=$(ls "$out"/mt.cg.[0-9]*)
$chk calls "$child" main __pathb_vst_storel 3
test "$($chk fn "$child" worker)" = 0
if [ "$have_vg" = 1 ]; then
  build "$out/mtg/libmtlib.so" --backend=pathb -g -shared -fPIC tests/profile-ir/mtlib.c
  build "$out/mtg/mtplug.so" --backend=pathb -g -shared -fPIC tests/profile-ir/mtplug.c
  build "$out/mtg/mt" -g -pthread tests/profile-ir/mt.c -L"$out/mtg" -lmtlib -Wl,-rpath,"$PWD/$out/mtg" -ldl
  valgrind --tool=callgrind --skip-plt=no --callgrind-out-file="$out/mtg/mt.vg" "$out/mtg/mt" "$PWD/$out/mtg/mtplug.so" > /dev/null 2>&1
  # 19 (20 in QBE's code), 28 and 33: the padding before the loops at 20, 29 and 34 (callgrind counts its nop on the line that falls
  # into it)
  $chk compare --skip-line=19 --skip-line=20 --skip-line=28 --skip-line=33 tests/profile-ir/mt.c "$out/mt.cg" "$out/mtg/mt.vg" lib_add plug_twice > "$out/mt.vg.cmp" ||
    { cat "$out/mt.vg.cmp"; exit 1; }
  # tick's line: the same instructions in each of the 8 * 200000 calls, none lost
  n=$(sed -n 's/^  ok   line tests\/profile-ir\/mt.c:15 .*nfcgrind=\([0-9]*\) .*/\1/p' "$out/mt.vg.cmp")
  test "$n" -gt 0
  test $((n % 1600000)) = 0
fi
# bytes across threads and objects (one closed before exit, whose tables the runtime copies): the same Ir, and bytes too
NFCXX_PROFILE_IR="$PWD/$out/mtb.cg" NFCXX_PROFILE_IR_BYTES=1 "$out/mt" "$PWD/$out/mtplug.so" > /dev/null
test "$($chk fn "$out/mtb.cg" worker)" = "$($chk fn "$out/mt.cg" worker)"
test "$($chk fn "$out/mtb.cg" plug_twice)" = 21
grep -qx "events: Ir Dlb Dsb Slb Ssb Du" "$out/mtb.cg"
# atomic counters are exact too; global ones lose updates under contention (not checked: it depends on the machine)
build "$out/mt_atomic" --profile-ir=atomic -pthread tests/profile-ir/mt.c -L"$out" -lmtlib -Wl,-rpath,"$PWD/$out" -ldl
NFCXX_PROFILE_IR="$PWD/$out/mt_atomic.cg" "$out/mt_atomic" > /dev/null
test "$($chk fn "$out/mt_atomic.cg" worker)" = "$($chk fn "$out/mt.cg" worker)"
# tls counters are local-exec: refused in position-independent code
if ./nfcxx --backend=pathb --profile-ir=tls -shared -fPIC tests/profile-ir/mtlib.c -o "$out/bad.so" > "$out/bad.log" 2>&1; then exit 1; fi
grep -q "tls counters are not position-independent" "$out/bad.log"
echo "  --profile-ir: threads, shared objects, dlopen and fork"

# C++ without libstdc++ in the link: names are demangled all the same
build "$out/plain" --profile-ir tests/profile-ir/plain.cpp
NFCXX_PROFILE_IR="$PWD/$out/plain.cg" "$out/plain" | grep -qx 20
grep -q "^c\?fn=([0-9]*) calc::twice(int)$" "$out/plain.cg"
$chk calls "$out/plain.cg" main "calc::twice(int)" 5

# separate compilation: the counted object links with --profile-ir (the runtime), or without it (its counters stay off)
./nfcxx --profile-ir -c tests/nfcgrind/prog.c -o "$out/sep.o" > "$out/sep.log" 2>&1
./nfcxx --profile-ir -pthread "$out/sep.o" -o "$out/sep" >> "$out/sep.log" 2>&1
NFCXX_PROFILE_IR="$PWD/$out/sep.cg" "$out/sep" > /dev/null || test $? = 3
test "$($chk fn "$out/sep.cg" fib)" = "$($chk fn "$p" fib)"
./nfcxx -pthread "$out/sep.o" -o "$out/sep_plain" >> "$out/sep.log" 2>&1
rm -f "$out/sep_plain.cg"
NFCXX_PROFILE_IR="$PWD/$out/sep_plain.cg" "$out/sep_plain" > /dev/null || test $? = 3
test ! -e "$out/sep_plain.cg"

# the gcc backend has no counters to write
if ./nfcxx --backend=gcc --profile-ir tests/nfcgrind/prog.c -o "$out/gcc" > "$out/gcc.log" 2>&1; then exit 1; fi
grep -q "needs the Path B backend" "$out/gcc.log"
echo "PASS tests/profile-ir"
