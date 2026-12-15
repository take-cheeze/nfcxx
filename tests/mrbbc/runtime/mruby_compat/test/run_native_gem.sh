#!/usr/bin/env bash
# Native mrbgem methods on the mrbbc runtime: builds mrbrt.c and native_gem_test.cpp (C++ written against the compatibility
# layer), runs it, and expects every check to pass. The test drives native methods through the runtime's dispatch with the
# lowered dispatcher's stub, so it needs no QBE and no program build. Needs the Onigmo library (tests/mrbbc/runtime/onigmo.sh).
# MRBBC_VALUE=8|4|16 picks the value layout; NATIVE_GC_STRESS=1 collects at every allocation (see the test).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
rt=$root/tests/mrbbc/runtime
onig_out=$("$rt/naraku.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
work=${TMPDIR:-/tmp}/native-gem.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
cc=${CC:-gcc}
cxx=${CXX:-g++}
v=${MRBBC_VALUE:-8}
# the collector: the conservative scan by default; NATIVE_GC_FLAGS="-DMRBBC_RC=1" frees by count (the natives' arena)
gcflags=${NATIVE_GC_FLAGS:--DMRBBC_GC_CONSERVATIVE=1}
# the test's presym table (its MRB_DATA_IVAR_ENTRY names), written the way a program writes its own
mkdir -p "$work/presym"
ruby "$rt/mruby_compat/gen_presym.rb" "$work/presym/nfcx_presym.h" "$here" >/dev/null
# the typed-native table (--typed-natives) is what the sources declare
ruby "$rt/mruby_compat/gen_typed_natives.rb" --check "$rt/mruby_compat/typed_natives.tsv" "$rt/mruby_compat"
"$cc" -std=c99 -Wall -Wextra -Wno-unused-parameter -Werror -DMRBBC_VALUE=$v $gcflags -I"$onig_inc" \
  -c "$rt/mrbrt.c" -o "$work/mrbrt.o"
"$cc" -std=c11 -Wall -Wextra -Werror -DMRBBC_VALUE=$v $gcflags \
  -I"$rt/mruby_compat" -I"$work/presym" -c "$here/native_c_gem.c" -o "$work/native_c_gem.o"
"$cxx" -std=c++17 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -DMRBBC_VALUE=$v $gcflags \
  -I"$rt/mruby_compat" -I"$work/presym" -I"$onig_inc" -o "$work/native_gem_test" "$here/native_gem_test.cpp" "$rt/mruby_compat/mruby_c.cpp" "$work/native_c_gem.o" "$work/mrbrt.o" "$onig_lib" -lm
"$work/native_gem_test" > "$work/out.txt"  # NATIVE_GC_STRESS is read by the test itself
cat "$work/out.txt"
grep -q "native gem milestone OK" "$work/out.txt"
# typed natives (NFCX_TYPED_NATIVE and nfcx::direct, mruby_native.h): the same runtime, no C gem
"$cxx" -std=c++17 -Wall -Wextra -Wno-unused-parameter -Werror -DMRBBC_VALUE=$v $gcflags -I"$rt/mruby_compat" -I"$work/presym" -I"$onig_inc" \
  -o "$work/typed_native_test" "$here/typed_native_test.cpp" "$rt/mruby_compat/mruby_c.cpp" "$work/mrbrt.o" "$onig_lib" -lm
"$work/typed_native_test" > "$work/typed.txt"
cat "$work/typed.txt"
grep -q "typed native milestone OK" "$work/typed.txt"
# typed natives' C shims (gen_typed_natives.rb --shims): the table of the test's own bodies, the shims generated from it, and
# a C caller that reaches each body through its prototype (the lowered code's call)
typed=$here/typed_shims
ruby "$rt/mruby_compat/gen_typed_natives.rb" "$work/shims.tsv" "$typed"
mkdir -p "$work/shims"
ruby "$rt/mruby_compat/gen_typed_natives.rb" --shims "$work/shims" "$work/shims.tsv"
# (the header's static helpers that a unit leaves unused are not warnings here)
shim_flags="-Wno-unused-variable -Wno-unused-function"
"$cxx" -std=c++17 -Wall -Wextra -Wno-unused-parameter $shim_flags -Werror -DMRBBC_VALUE=$v $gcflags \
  -I"$rt/mruby_compat" -I"$work/presym" -I"$onig_inc" -c "$typed/bodies.cpp" -o "$work/shim_bodies.o"
"$cxx" -std=c++17 -Wall -Wextra -Wno-unused-parameter $shim_flags -Werror -DMRBBC_VALUE=$v $gcflags \
  -I"$rt/mruby_compat" -I"$work/presym" -I"$onig_inc" -I"$work/shims" -c "$work/shims/nfcx_typed_shims.cpp" -o "$work/shim_glue.o"
"$cc" -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=$v $gcflags -I"$rt" -I"$work/shims" \
  -c "$typed/typed_shim_c_test.c" -o "$work/typed_shim_c_test.o"
"$cxx" -o "$work/typed_shim_test" "$work/typed_shim_c_test.o" "$work/shim_bodies.o" "$work/shim_glue.o" "$work/mrbrt.o" "$onig_lib" -lm
"$work/typed_shim_test" > "$work/shim.txt"
cat "$work/shim.txt"
grep -q "typed shim milestone OK" "$work/shim.txt"
