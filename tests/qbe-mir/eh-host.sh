#!/usr/bin/env bash
# Exceptions thrown in code qbemir compiled, caught by a native (g++) caller and in the code itself, and a local function's
# class result: eh-host/jit.cpp through nfcxx (Path B)
# to IL, run inside eh-host/host.cpp, which links libqbemir.a. Needs scripts/setup-qbe-mir.sh and a Path B nfcxx.
# QBEMIR_ARCH (tests/qbe-mir/arch.sh): the IL is made on the host, the host program built with $CXX and run there;
# aarch64's IL for QBE's arm64 (arch.sh's qmpb).
set -u
cd "$(dirname "$0")/../.."
root=$PWD
. tests/qbe-mir/arch.sh
[ -f "$qmdir/libqbemir.a" ] || { echo "qbe-mir: run scripts/setup-qbe-mir.sh first" >&2; exit 2; }
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
env "${qmpb[@]:0:4}" PATHB_KEEP="$d" NFCXX_PATH=b ./nfcxx tests/qbe-mir/eh-host/jit.cpp -o "$d/native" || exit 1
env "${qmpb[@]}" scripts/pathb-ssa-build --il="$d/jit.ssa" ${qmil[@]+"${qmil[@]}"} -o /dev/null "$d/jit.ir" || exit 1
${CXX:-g++} -O2 -I tools/qbe-mir tests/qbe-mir/eh-host/host.cpp "$qmdir/libqbemir.a" -rdynamic -ldl -lm -lpthread \
  -o "$d/host" || exit 1
# by MIR and by the sljit tier; then each with the code cache, filled and loaded: the second run's code and exception tables
# must be the image's
fail=0
check() {   # NAME WANT ARGS...
  local n=$1 want=$2 out rc
  shift 2
  out=$(${qmexec[@]+"${qmexec[@]}"} "$d/host" "$d/jit.ssa" "$@" 2>&1); rc=$?
  if [ $rc = 0 ] && [ "$out" = "$want" ]; then echo "qbe-mir eh-host: ok ($n)"
  else echo "qbe-mir eh-host: FAIL ($n: status $rc, says [$out], not [$want])"; fail=1; fi
}
for t in mir sljit; do
  mkdir "$d/cache-$t"
  check "$t" "" $t
  check "$t, cache filled" "" $t "$d/cache-$t"
  check "$t, from the cache's image" image $t "$d/cache-$t"
done
exit $fail
