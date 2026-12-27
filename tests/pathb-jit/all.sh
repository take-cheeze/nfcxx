#!/usr/bin/env bash
# The suites of tools/pathb-jit (docs/notes/pathb-jit.md), one after another (they use all processors), beside gdb's, which uses one.
#   tests/pathb-jit/all.sh      PATHB_JIT_ARCH=aarch64 or riscv64: for that machine, with its cross compilers and qemu (arch.sh);
#                               and PATHB_JIT_MACHO=1: as on macOS
cd "$(dirname "$0")" || exit 2
fail=0 gdb=
if [ -z "${PATHB_JIT_ARCH:-}" ] && [ "$(uname -s)" != Darwin ]; then
  log=$(mktemp); trap 'rm -f "$log"' EXIT
  ruby ../../scripts/pathb-jit.rb --quiet || exit 2
  ./gdb.sh > "$log" 2>&1 & gdb=$!
fi
for s in run host asm cache cases; do ./$s.sh || fail=1; done
./fuzz.sh 25 48 || fail=1   # (seeds that found something, 29, 30 and 43, are among them)
[ -z "$gdb" ] || { wait "$gdb" || fail=1; cat "$log"; }
exit $fail
