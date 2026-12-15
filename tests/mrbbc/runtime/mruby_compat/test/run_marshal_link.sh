#!/usr/bin/env bash
# Builds mruby-marshal (3rd/mruby-marshal/src/marshal.cpp) against the compatibility layer alone (its mruby.h and mruby/*.h stand
# in for mruby's own headers: no mruby tree is needed), links it with the mrbbc runtime, and runs marshal_link_test.cpp: mrb_marshal_dump and mrb_marshal_load on the 28 values of marshal_test.c and three objects.
# The output is compared with marshal_link_expected.txt: the gem's own bytes. 21 cases are exactly CRuby's Marshal.dump; the
# 7 string cases are the gem's bare strings (it writes no encoding wrapper), so they differ from CRuby by design. Of the
# objects, two are CRuby's bytes; the third sets its names in another order, which the gem writes sorted.
set -eu
root=$(cd "$(dirname "$0")/../../../../.." && pwd)
rt=$root/tests/mrbbc/runtime
onig_out=$("$rt/naraku.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
mr=$root/3rd/mruby-marshal
work=${TMPDIR:-/tmp}/marshal-link.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
cxx=${CXX:-g++}
cc=${CC:-gcc}
"$cc" -std=c99 -Wall -Wextra -Wno-unused-parameter -Werror -DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1 -I"$onig_inc" -c "$rt/mrbrt.c" -o "$work/mrbrt.o" -lm
"$cxx" -std=c++17 -O1 -c -I"$rt/mruby_compat" -I"$mr/include" \
  -DMRUBY_RELEASE_MAJOR=4 -DMRUBY_RELEASE_MINOR=0 -DMRBBC_VALUE=8 "$mr/src/marshal.cpp" -o "$work/marshal.o"
"$cxx" -std=c++17 -Wall -Wno-unused-parameter -Wno-unused-variable -DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1 \
  -I"$rt/mruby_compat" -o "$work/marshal_link_test" "$rt/mruby_compat/test/marshal_link_test.cpp" \
  "$work/marshal.o" "$work/mrbrt.o" "$onig_lib" -lm
"$work/marshal_link_test" > "$work/got.txt"
if diff -q "$rt/mruby_compat/test/marshal_link_expected.txt" "$work/got.txt" >/dev/null; then
  echo "marshal link: mruby-marshal's output matches the expected bytes (31 cases, every dump reloads)"
else
  echo "FAIL marshal link:"; diff "$rt/mruby_compat/test/marshal_link_expected.txt" "$work/got.txt" | head -20; exit 1
fi
