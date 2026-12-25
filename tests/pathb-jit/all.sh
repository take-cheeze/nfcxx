#!/usr/bin/env bash
# The suites of tools/pathb-jit (docs/notes/pathb-jit.md), one after another (they use all processors).
#   tests/pathb-jit/all.sh      PATHB_JIT_ARCH=aarch64 or riscv64: for that machine, with its cross compilers and qemu (arch.sh);
#                               and PATHB_JIT_MACHO=1: as on macOS
cd "$(dirname "$0")" || exit 2
fail=0
for s in run host asm cache cases; do ./$s.sh || fail=1; done
[ -n "${PATHB_JIT_ARCH:-}" ] || [ "$(uname -s)" = Darwin ] || ./gdb.sh || fail=1
exit $fail
