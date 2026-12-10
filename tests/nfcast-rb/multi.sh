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
echo "nfcast-rb multi: $(grep -c '^ok ' "$work/out.txt") checks pass"
