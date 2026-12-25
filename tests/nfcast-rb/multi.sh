#!/usr/bin/env bash
# nfcast-rb's World: several modules in one runtime, loaded at run time through the mruby API (docs/notes/nfcast-rb.md,
# "Several modules and run-time definitions"). Builds world_test.cpp with the World, the interpreter and the runtime
# (scripts/nfcast-rb-world-build.rb) and runs it: two loads sharing classes (calls, reopening, subclassing), methods defined
# from C++ called from Ruby, Ruby called from C++, exceptions both ways, a syntax error and a raising top level.
# LOWER=PATH uses a built mrbbc_lower (else one is built from tools/mrbbc). Exit 77 (skip) without mrbc_rb (Prism; run under
# bundle exec).
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
MRBC=${MRBC:-$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb}
# no fallback mrbc: mrbc_rb's own message of a parse error is what tells a syntax error (PipelineCompiler)
unset MRBC_FALLBACK
if [ ! -x "$MRBC" ]; then
  echo "nfcast-rb multi: skipped (needs mrbc_rb)"
  exit 77
fi
work=$(mktemp -d "${TMPDIR:-/tmp}/nfcast-rb-multi.XXXXXX")
trap 'rm -rf "$work"' EXIT
LOWER=${LOWER:-}
if [ -z "$LOWER" ]; then
  src=$root/tools/mrbbc
  c++ -std=c++17 -O1 -I"$src" -o "$work/lower" "$src/mrb_rite.cpp" "$src/mrb_lower.cpp" "$src/mrbbc_lower_main.cpp" || exit 1
  LOWER=$work/lower
fi
ruby "$root/scripts/nfcast-rb-world-build.rb" "$work/world_test" "$root/tests/nfcast-rb/world_test.cpp" > /dev/null || exit 1
TMPDIR=$work "$work/world_test" "$MRBC" "$LOWER" > "$work/out.txt" 2>&1
st=$?
if [ $st -ne 0 ] || ! grep -q '^world test OK$' "$work/out.txt"; then
  cat "$work/out.txt"
  echo "nfcast-rb multi: FAILED"
  exit 1
fi
# AOT_MODULE (World::adopt): an engine compiled to C and linked into the host, with a source loaded on top of it
aot_fail() { echo "nfcast-rb multi: FAILED (adopt: $1)"; exit 1; }
"$MRBC" -o "$work/aot_engine.mrb" "$root/tests/nfcast-rb/aot_engine.rb" || aot_fail mrbc
"$LOWER" --value=8 --pointer=8 --module=0,0 "$work/aot_engine.mrb" > "$work/aot_engine.ir" || aot_fail lower
ruby "$root/scripts/pathb-c-emit.rb" "$work/aot_engine.ir" > "$work/aot_engine.c" || aot_fail emit
"${CC:-cc}" -std=gnu99 -O1 -w -DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1 -I"$root/tests/mrbbc/runtime" \
  -Dmrbbc_user_call=aot_user_call -Dmrbbc_user_call_kw=aot_user_call_kw -Dmrbbc_user_yield=aot_user_yield \
  -Dmrb_irep_0=aot_irep_0 -c "$work/aot_engine.c" -o "$work/aot_engine.o" || aot_fail cc
# the numbers the module has: one past its highest mrb_mN and mrb_bN
count() { grep -oE "^(void|int) mrb_$1[0-9]+\\(" "$work/aot_engine.c" | grep -oE '[0-9]+' | sort -n | tail -1 | awk '{print $1 + 1}'; }
ruby "$root/scripts/nfcast-rb-world-build.rb" "$work/aot_test" "$root/tests/nfcast-rb/aot_test.cpp" "$work/aot_engine.o" \
  > /dev/null || aot_fail build
methods=$(count m) blocks=$(count b)
TMPDIR=$work "$work/aot_test" "$MRBC" "$LOWER" "${methods:-0}" "${blocks:-0}" > "$work/aot.txt" 2>&1 &&
  grep -q '^aot test OK$' "$work/aot.txt" || { cat "$work/aot.txt"; aot_fail run; }
checks=$(grep -c '^ok ' "$work/out.txt")
# WORLD_TIER: the world test with every load compiled (sync), then run again from the cached objects
tier=
QBE=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")}
if [ -x "$QBE" ]; then
  for pass in compiled cached; do
    NFCAST_RB_WORLD_TIER=sync NFCAST_RB_CACHE="$work/tier" NFCAST_RB_VERBOSE=1 QBE="$QBE" TMPDIR=$work \
      "$work/world_test" "$MRBC" "$LOWER" > "$work/tier.txt" 2>&1
    if ! grep -q '^world test OK$' "$work/tier.txt" || grep -q '^nfcast-rb: interpreting' "$work/tier.txt" ||
      [ "$(grep -c '^nfcast-rb: running compiled' "$work/tier.txt")" -lt 7 ]; then
      grep -v '^nfcast-rb: running' "$work/tier.txt" | tail -20
      echo "nfcast-rb multi: FAILED (compiled tier, $pass)"
      exit 1
    fi
  done
  tier="; the compiled tier passes the world test"
fi

# IR_CACHE: a second process compiles only what failed to compile in the first, a changed tool compiles everything
# again, and a directory others can write to is not used
printf '#!/bin/sh\necho x >> "%s"\nexec "%s" "$@"\n' "$work/compiles" "$MRBC" > "$work/mrbc-counted"
chmod +x "$work/mrbc-counted"
cached_run() {
  : > "$work/compiles"
  NFCAST_RB_IR_CACHE=$1 TMPDIR=$work "$work/world_test" "$work/mrbc-counted" "$LOWER" > "$work/cached.txt" 2>&1 &&
    grep -q '^world test OK$' "$work/cached.txt" || { cat "$work/cached.txt"; echo "nfcast-rb multi: FAILED (IR cache run)"; exit 1; }
  compiles=$(wc -l < "$work/compiles")
}
cached_run "$work/ir"; cold=$compiles
cached_run "$work/ir"; warm=$compiles
touch -d '2001-01-01' "$work/mrbc-counted"
cached_run "$work/ir"; touched=$compiles
mkdir "$work/open"; chmod 777 "$work/open"
cached_run "$work/open"; open=$compiles
# (the world test has one syntax error and no other failing load: a failed compile is not kept)
if [ "$cold" -lt 5 ] || [ "$warm" -ne 1 ] || [ "$touched" -ne "$cold" ] || [ "$open" -ne "$cold" ] || [ -n "$(ls "$work/open")" ]; then
  echo "nfcast-rb multi: FAILED (IR cache: $cold compiles cold, $warm warm, $touched after the tool changed, $open with an open directory)"
  exit 1
fi
echo "nfcast-rb multi: $checks checks pass; a compiled engine takes a loaded source; the IR cache skips the compile ($cold compiles, then $warm)$tier"
