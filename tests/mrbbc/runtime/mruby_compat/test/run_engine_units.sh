#!/usr/bin/env bash
# Engine units compiled from the rpg-maker-clone sources as they are and driven through the compatibility layer:
# RGSS::Profiler (mruby-rgss/src/profiler.cxx) and the LCF gem's CP932 codec (mruby-lcf/src/lcf.cxx). Both sources live in
# that repository, so it is the argument (or RPG_MAKER_CLONE). Not part of run.sh, like run_rgss_audio.sh.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
rt=$root/tests/mrbbc/runtime
rpg=${1:-${RPG_MAKER_CLONE:?usage: run_engine_units.sh RPG_MAKER_CLONE_DIR}}
onig_out=$("$rt/onigmo.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
work=${TMPDIR:-/tmp}/engine-units.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
cxx=${CXX:-g++}
inc="-I$rt/mruby_compat -I$rt -I$rpg/include -I$rpg/mruby-rgss/src -I$rpg/mruby-lcf/src -I$rpg/3rd/uni-algo/include -I$rpg/3rd/stb"
gen=$work/gen; mkdir -p "$gen"
ruby "$rt/mruby_compat/gen_presym.rb" "$rt/mruby_compat/nfcx_presym.h" "$rpg/mruby-rgss/src" "$rpg/mruby-lcf/src" "$rpg/app/wio/src" "$rt/mruby_compat" "$rpg/3rd/mruby-stringio/src" >/dev/null
# the generated tables of the engine (bestfit932 and the shinonome font) come from the checkout's data
(cd "$gen" && cp932_table=$rpg/data/unicode-mappings/bestfit932.txt ruby "$rpg/mruby-lcf/cp932_to_unicode.rb" >/dev/null)
"$cxx" -std=c++17 -c -w $inc "$rpg/mruby-rgss/src/profiler.cxx" -o "$work/profiler.o"
"$cxx" -std=c++17 -c -w $inc -I"$gen" "$rpg/mruby-lcf/src/lcf.cxx" -o "$work/lcf.o"
"$cxx" -std=c++17 -c -w -I"$gen" "$gen/cp932.cc" -o "$work/cp932.o"
cc -std=c99 -w -DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1 -I"$onig_inc" -c "$rt/mrbrt.c" -o "$work/mrbrt.o"
"$cxx" -std=c++17 -w $inc -c "$here/engine_profiler_driver.cpp" -o "$work/prof_driver.o"
"$cxx" -std=c++17 -w $inc -c "$here/engine_lcf_driver.cpp" -o "$work/lcf_driver.o"
"$cxx" "$work/prof_driver.o" "$work/profiler.o" "$work/mrbrt.o" "$onig_lib" -lm -o "$work/profiler_check"
"$cxx" "$work/lcf_driver.o" "$work/lcf.o" "$work/cp932.o" "$work/mrbrt.o" "$onig_lib" -lm -o "$work/lcf_check"
"$work/profiler_check"
"$work/lcf_check"
echo "engine units: the profiler and the LCF codec run as their sources say"
