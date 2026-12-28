#!/usr/bin/env bash
# Cached and incremental builds against clean builds, function by function (scripts/objcheck.rb,
# scripts/objcheck-edits.rb; docs/notes/cxx-driver.md "Checking the caches against a clean build").
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
export PATHB_CPFE=${PATHB_CPFE:-$root/build/pathb/cmake/bin/cpfe}
if [ ! -x "$PATHB_CPFE" ]; then
  echo "objcheck: skipped ($PATHB_CPFE not built; run scripts/setup-pathb.sh)"
  exit 0
fi
unset NFCXX_CACHE NFCXX_CACHE_LOG NFCXX_BACKEND NFCXX_NO_PCH
tmp=$(mktemp -d "${TMPDIR:-/tmp}/objcheck.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
nfcxx=$root/nfcxx
objcheck() { ruby "$root/scripts/objcheck.rb" "$@"; }
fail() { echo "objcheck: FAIL: $*" >&2; exit 1; }

# 1. The comparison itself: it tolerates where definitions are, and sees each kind of change.
prog() { # CONSTANT STRING GLOBAL LINKAGE ORDER
  printf 'extern "C" int puts(const char *);\n%sint g = %s;\n' "$4" "$3"
  local a="int a(int x) { puts(\"$2\"); return x * $1 + g; }" b="double b(double y) { return y * 2.5; }"
  if [ "$5" = ab ]; then printf '%s\n%s\n' "$a" "$b"; else printf '%s\n%s\n' "$b" "$a"; fi
}
build() { prog "${@:2}" >s.cpp; "$nfcxx" -c s.cpp -o "$1.o" >/dev/null; }
build base 3 hi 4 "" ab
build moved 3 hi 4 "" ba
objcheck base.o moved.o || fail "functions in another order are a difference"
n=0
for change in "5 hi 4" "3 ho 4" "3 hi 9" "3 hi 4 static"; do
  read -r k s g l <<<"$change"
  build "changed$n" "$k" "$s" "$g" "${l:+$l }" ab
  if objcheck base.o "changed$n.o" >/dev/null; then fail "a change is not seen: $change"; fi
  n=$((n + 1))
done
echo "objcheck: the comparison: ok"

# 2. Scripted random edits.
edits() { ruby "$root/scripts/objcheck-edits.rb" "$@" || fail "objcheck-edits.rb $*"; }
edits --target=fncache,objcache --steps=8 --seed=1
edits --target=cache,pch --steps=2 --seed=2
edits --target=cache-gcc --steps=1 --seed=3

# 3. Known stale hits of the compile cache: its header list is the host preprocessor's (-M), which is not what the front
# end reads. Each one is asserted to be still there, so a fix of the key turns this red until the case is moved to a check.
stale() { # NAME FLAGS SOURCE EDIT
  rm -rf store log e.h opt.h blob.bin
  echo 'inline int v() { return 1; }' >e.h
  printf 'AAAA' >blob.bin
  printf '%b' "$3" >s.cpp
  "$nfcxx" --cache="$tmp/store" $2 -c s.cpp -o s.o >/dev/null || fail "$1: compile"
  eval "$4"
  "$nfcxx" --cache="$tmp/store" --cache-log=log $2 -c s.cpp -o s.o >/dev/null || fail "$1: compile"
  "$nfcxx" $2 -c s.cpp -o clean.o >/dev/null || fail "$1: clean compile"
  grep -qx hit log || fail "$1: no longer a hit; make it a check"
  if objcheck s.o clean.o >/dev/null; then fail "$1: the hit is now the clean object; make it a check"; fi
  echo "objcheck: KNOWN MISMATCH (stale compile cache hit): $1"
}
edit_header="echo 'inline int v() { return 2; }' >e.h"
guarded() { printf '#ifdef %s\\n#include "e.h"\\n#else\\nint v() { return 0; }\\n#endif\\nint f() { return v(); }\\n' "$1"; }
stale "header included under __EDG__" "" "$(guarded __EDG__)" "$edit_header"
stale "header included under _OPENMP with -fopenmp" -fopenmp "$(guarded _OPENMP)" "$edit_header"
stale "header included under __CHAR_UNSIGNED__ with -funsigned-char" -funsigned-char "$(guarded __CHAR_UNSIGNED__)" "$edit_header"
stale "__has_include of a header that appears" "" \
  '#if __has_include("opt.h")\nint f() { return 1; }\n#else\nint f() { return 0; }\n#endif\n' "touch opt.h"
stale ".incbin file edited" "" \
  'asm(".section .rodata\\n.globl blob\\nblob: .incbin \\"blob.bin\\"\\n.previous\\n");\nint f() { return 1; }\n' "printf BBBB >blob.bin"
stale "__TIME__ without SOURCE_DATE_EPOCH" "" 'const char *f() { return __TIME__; }\n' "sleep 1.1"
echo "objcheck: ok"
