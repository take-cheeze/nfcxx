#!/usr/bin/env bash
# qbemir's IL reader (tools/qbe-mir/il-parse.c; docs/notes/qbe-mir.md, "The reader"):
#   - what it refuses, with its messages, and units taken after them (reader-host.c);
#   - a volatile load is made exactly once, in its place, used or not, by MIR at each level and by sljit (vload-host.c);
#   - scripts/setup-qbe-mir.sh names nothing of 3rd/qbe.
#   tests/qbe-mir/reader.sh          build first: scripts/setup-qbe-mir.sh; QBEMIR_ARCH: tests/qbe-mir/arch.sh
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"
[ -f "$qmdir/libqbemir.a" ] || { echo "qbe-mir reader: ${qmdir#$root/}/libqbemir.a is not built (scripts/setup-qbe-mir.sh)" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail=0
for h in reader vload; do
  ${CC:-cc} -O1 -Wall -I"$root/tools/qbe-mir" -o "$tmp/$h" "$root/tests/qbe-mir/$h-host.c" "$qmdir/libqbemir.a" \
    -rdynamic -ldl -lm -lpthread || exit 1
done
check() {   # NAME PROGRAM ARGS...
  local n=$1 out rc
  shift
  out=$(${qmexec[@]+"${qmexec[@]}"} "$@" 2>&1); rc=$?
  if [ $rc = 0 ]; then echo "ok   $n"; else echo "FAIL $n (status $rc): $out"; fail=1; fi
}
check "messages" "$tmp/reader"
check "messages, sljit" "$tmp/reader" --sljit
for o in 0 1 2 3; do check "volatile loads, MIR -O$o" "$tmp/vload" -O $o; done
check "volatile loads, MIR eager" "$tmp/vload" --eager
check "volatile loads, sljit" "$tmp/vload" --sljit
if grep -v '^#' "$root/scripts/setup-qbe-mir.sh" | grep -n '3rd/qbe'; then echo "FAIL setup-qbe-mir.sh uses 3rd/qbe"; fail=1; fi
exit $fail
