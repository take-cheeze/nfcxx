#!/usr/bin/env bash
# The msgpack fallback on mrbrt: builds the mrbrt runtime, the fork's mruby-marshal, the fallback glue (built as C++ against the
# compatibility layer), the embedded-CRuby VM, and msgpack_fallback_test.cpp, then runs the test on the msgpack extension.
# usage: run_msgpack_fallback.sh MSGPACK_SO   (msgpack.so built against this ruby: `ruby extconf.rb && make` in the gem's ext dir)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
rt=$root/tests/mrbbc/runtime
onig_out=$("$rt/onigmo.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
fb=$root/tools/cext2mrbgem/cruby_fallback
mr=$root/3rd/mruby
so=${1:?usage: run_msgpack_fallback.sh MSGPACK_SO}
work=${TMPDIR:-/tmp}/msgpack-fallback.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
inc=$(ruby -e 'print RbConfig::CONFIG["rubyhdrdir"]')
arch=$(ruby -e 'print RbConfig::CONFIG["arch"]')
libdir=$(ruby -e 'print RbConfig::CONFIG["libdir"]')
gcc -std=c99 -Wall -Wno-unused-parameter -Werror -DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1 -I"$onig_inc" -c "$rt/mrbrt.c" -o "$work/mrbrt.o" -lm
gcc -std=c99 -Wall -Wno-unused-parameter -c -I"$inc" -I"$inc/$arch" "$fb/nfcx_cruby_vm.c" -o "$work/vm.o"
g++ -std=c++17 -Wall -Wno-unused-parameter -DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1 -c -x c++ -I"$rt/mruby_compat" "$fb/nfcx_cruby_glue.c" -o "$work/glue.o"
g++ -std=c++17 -O1 -c -I"$rt/mruby_compat" -I"$mr/mrbgems/mruby-marshal/include" -I"$mr/include" \
  -DMRUBY_RELEASE_MAJOR=4 -DMRUBY_RELEASE_MINOR=0 -DMRBBC_VALUE=8 "$mr/mrbgems/mruby-marshal/src/marshal.cpp" -o "$work/marshal.o"
g++ -std=c++17 -Wall -Wno-unused-parameter -DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1 -I"$rt/mruby_compat" \
  -o "$work/msgpack_fallback_test" "$here/msgpack_fallback_test.cpp" "$work/glue.o" "$work/vm.o" "$work/marshal.o" "$work/mrbrt.o" "$onig_lib" \
  -L"$libdir" -lruby -Wl,-rpath,"$libdir" -lm
"$work/msgpack_fallback_test" "$so"
