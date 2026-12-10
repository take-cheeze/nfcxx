#!/usr/bin/env bash
# An exception thrown in code qbemir compiled, caught by a native (g++) caller: eh-host/jit.cpp through nfcxx (Path B)
# to IL, run inside eh-host/host.cpp, which links libqbemir.a. Needs scripts/setup-qbe-mir.sh and a Path B nfcxx.
# QBEMIR_ARCH=aarch64: the IL for QBE's arm64 target (PATHB_QBE_TARGET; the front end is the host's), the host built
# with the cross g++ and run under qemu (tests/qbe-mir/arch.sh).
set -u
cd "$(dirname "$0")/../.."
root=$PWD
. tests/qbe-mir/arch.sh
[ -f "$qmdir/libqbemir.a" ] || { echo "qbe-mir: run scripts/setup-qbe-mir.sh first" >&2; exit 2; }
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
# another target's: nfcxx with the host's compiler, and only the IL (its assembly is not for this assembler)
host=() ilonly=(); [ -z "${qmemu[*]}" ] || host=(env -u CC -u CXX) ilonly=(--il-only)
"${host[@]}" env PATHB_KEEP="$d" NFCXX_PATH=b ./nfcxx tests/qbe-mir/eh-host/jit.cpp -o "$d/native" || exit 1
PATHB_QBE_TARGET=$qmqbe scripts/pathb-ssa-build --il="$d/jit.ssa" "${ilonly[@]}" -o /dev/null "$d/jit.ir" || exit 1
${CXX:-g++} -O2 -I tools/qbe-mir tests/qbe-mir/eh-host/host.cpp "$qmdir/libqbemir.a" -rdynamic -ldl -lm -lpthread \
  -o "$d/host" || exit 1
if "${qmemu[@]}" "$d/host" "$d/jit.ssa"; then echo "qbe-mir eh-host: ok"; else echo "qbe-mir eh-host: FAIL ($?)"; exit 1; fi
