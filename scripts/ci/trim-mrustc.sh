#!/usr/bin/env bash
# Reduce a finished scripts/setup-mrustc.sh build (6.7 GB) to what the monomir route and its helpers use (about 200 MB),
# for the CI cache: the compiler, the compiled standard library, and the objects and headers that
# scripts/setup-mrustc-session.sh links the session and snapshot compilers from, without their debug information.
#   scripts/ci/trim-mrustc.sh BUILD/mrustc OUT   writes OUT, which must not exist; BUILD is left as it is
set -euo pipefail
[ $# = 2 ] || { echo "usage: $0 build/mrustc OUT" >&2; exit 2; }
from=$(cd "$1" && pwd) out=$2
[ ! -e "$out" ] || { echo "$0: $out exists" >&2; exit 1; }
[ -f "$from/built-tree" ] || { echo "$0: $from has no finished build" >&2; exit 1; }
mkdir -p "$out/src/bin"
out=$(cd "$out" && pwd)
cd "$from/src"
cp -p bin/mrustc bin/mrustc.a bin/common_lib.a "$out/src/bin/"
{
  printf '%s\n' .obj/main.o .obj/ast/crate.o .obj/hir_conv/bind.o
  find src tools/common -name '*.h' -o -name '*.hpp'
  # (not the library's C, which its objects were compiled from, nor the snapshot images, which a machine makes itself)
  find output-1.90.0 -path '*/nfcxx-snapshot' -prune -o -type f ! -name '*.rlib.c' -print
} | tar cf - -T - | tar xf - -C "$out/src"
strip -g "$out"/src/bin/*.a "$out"/src/.obj/main.o "$out"/src/.obj/*/*.o
cp -p "$from/built-tree" "$out/"   # last: its presence says that the tree is whole
