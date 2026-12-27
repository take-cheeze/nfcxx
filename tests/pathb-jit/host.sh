#!/usr/bin/env bash
# Programs that use the library of tools/pathb-jit (docs/notes/pathb-jit.md), linked with libpathb-jit.a (tests/pathb-jit/host/):
#   errors    what it refuses, with its messages
#   vload     a volatile load is made exactly once, in its place, used or not
#   eh        exceptions through its code, from and to the host's
#   threads   contexts in several threads at once
#   update    units after the link: new code for a function, units that are removed, memory that does not grow
#   profile   the counts of entries and loops, and what indirect calls called
#   tier      a hot function compiled again: its small callees inlined, a test for the one callee of an indirect call
#   osr       a frame that leaves its code in a loop for the function's continuation there (pathb_jit_osr)
#   auto      all of that by itself (pathb_jit_auto), with a thread and without, and from the code cache
#   tests/pathb-jit/host.sh      PATHB_JIT_ARCH: tests/pathb-jit/arch.sh
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/pathb-jit/arch.sh"
h=$root/tests/pathb-jit/host fail=0
build() {
  local mac= relax=
  # (relaxing the whole library takes RISC-V's linker over a minute for each program)
  [ "$jitarch" != riscv64 ] || relax=-Wl,--no-relax
  [ "$jitos" = Linux ] || mac=-DPATHB_JIT_MACHO
  $CXX -std=c++17 -O1 -Wall -Wextra -I "$root/tools/pathb-jit" -o "$tmp/$1" "$h/$1.cpp" "$jit/libpathb-jit.a" -rdynamic $mac $relax -ldl -lpthread
}
run() {   # PROGRAM ARGS...
  local n=$1
  shift
  timeout 100 ${jitexec[@]+"${jitexec[@]}"} "$tmp/$n" "$@" > "$tmp/$n.log" 2>&1 && return
  echo "FAIL $n: status $?"
  grep -v '^ok ' "$tmp/$n.log" | head -5
  return 1
}
pids=()
for n in errors vload eh threads update profile tier osr auto; do build $n & pids+=($!); done
throw=()   # (Path B's part needs nfcxx)
if (cd "$root" && env ${jitenv[@]+"${jitenv[@]:0:4}"} PATHB_KEEP="$tmp" NFCXX_PATH=b ./nfcxx -c tests/pathb-jit/host/throw.cpp -o "$tmp/throw.o" &&
    env ${jitenv[@]+"${jitenv[@]}"} scripts/pathb-ssa-build --il="$tmp/throw.ssa" --il-only "$tmp/throw.ir") > "$tmp/err" 2>&1; then throw=("$tmp/throw.ssa")
else echo "FAIL throw.cpp: $(head -2 "$tmp/err")"; fail=1; fi
for p in "${pids[@]}"; do wait "$p" || { echo "FAIL a program does not build"; exit 1; }; done
mkdir "$tmp/cache" "$tmp/cache2" "$tmp/cache3" "$tmp/cache4" "$tmp/cache5"
run errors || fail=1
run vload || fail=1
run eh "$h/eh.ssa" "$h/eh-rec.ssa" "$h/eh-pads.ssa" "$tmp/cache" ${throw[@]+"${throw[@]}"} || fail=1
run threads "$h/kernels.ssa" || fail=1
run update "$h/kernels.ssa" "$tmp/cache2" || fail=1
run profile "$h/kernels.ssa" "$tmp/cache3" || fail=1
run tier || fail=1
run osr "$tmp/cache4" || fail=1
run auto "$tmp/cache5" || fail=1
echo "pathb-jit host: $(cat "$tmp"/{errors,vload,eh,threads,update,profile,tier,osr,auto}.log | grep -c '^ok ') passed$([ $fail = 0 ] || echo ", FAILED")"
exit $fail
