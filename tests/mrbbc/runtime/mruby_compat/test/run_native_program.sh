#!/usr/bin/env bash
# A Ruby program calls native methods on the mrbbc runtime: bc2cpp lowers native_program/app.rb (its sends of
# initialize, add, value and others are native names, BC2CPP_MRBBC_NATIVE), scripts/mrbbc-codegen generates the assembly, and driver.cpp (C++ against the
# compatibility layer) defines class Counter and runs the program. The output must be native_program/expected.txt.
# Needs what the mrbbc backend needs: the pinned prism gem (Gemfile; `bundle install`), a C compiler, and the Onigmo library.
# RUBY_CMD overrides the Ruby command (default `bundle exec ruby`), e.g. RUBY_CMD=ruby with the gems installed elsewhere.
# MRBBC_BC2CPP_FLAGS goes to bc2cpp (for example "--mrbbc-no-ic --mrbbc-shared-dispatch", the Wio firmware's dispatch).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
rt=$root/tests/mrbbc/runtime
ruby_cmd=${RUBY_CMD:-bundle exec ruby}
value=${MRBBC_VALUE:-8}
case "$value" in 8|4|16) ;; *) echo 'MRBBC_VALUE must be 8, 4 or 16' >&2; exit 2 ;; esac
cd "$root"
scripts/setup-mrbbc.sh >/dev/null
scripts/mrbbc-codegen --check
onig_out=$("$rt/naraku.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
work=${TMPDIR:-/tmp}/native-program.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
export BC2CPP_MRBBC_NATIVE=initialize,add,value,visit,collect,marked,dump,load
OUT_DIR=$work OUT_SYMBOL=app $ruby_cmd bc2cpp/tools/bc2cpp/bc2cpp.rb --mrbbc-value="$value" ${MRBBC_BC2CPP_FLAGS:-} "$here/native_program/app.rb" > "$work/app.ir"
$ruby_cmd scripts/pathb-qbe-emit.rb "$work/app.ir" > "$work/app.ssa"
scripts/mrbbc-codegen "$work/app.ssa" > "$work/app.s"
cc -c -x assembler "$work/app.s" -o "$work/app.o"
c++ -std=c++17 -w -DMRBBC_VALUE="$value" -DMRBBC_GC_CONSERVATIVE=1 -I"$onig_inc" -I"$rt/mruby_compat" \
  -c "$here/native_program/driver.cpp" -o "$work/driver.o"
cc -std=c99 -w -DMRBBC_VALUE="$value" -DMRBBC_GC_CONSERVATIVE=1 -I"$onig_inc" -c "$rt/mrbrt.c" -o "$work/mrbrt.o"
c++ "$work/driver.o" "$work/app.o" "$work/mrbrt.o" "$onig_lib" -lm -o "$work/app"
"$work/app" > "$work/out.txt"
if diff -u "$here/native_program/expected.txt" "$work/out.txt"; then
  echo "native program: a lowered Ruby program ran its native methods (output as expected)"
else
  echo "FAIL native program" >&2
  exit 1
fi
