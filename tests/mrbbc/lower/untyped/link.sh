#!/usr/bin/env bash
# The derived rows' direct calls, linked and run (gen_names.rb --shims): each program with a NAME.want and a direct call
# (its "# shims:" line above 0) is lowered with the table, emitted as C (scripts/pathb-c-emit.rb), compiled with the generated
# shims (nfcx_untyped_shims.cpp) and natives_mrb.c, linked with the runtime (tests/mrbbc/runtime: mrbrt.c and driver.c), run, and
# its value must be the .want. A program that also dispatches a send to a native (derived_opt) is not run: the native is not
# registered in this link. CRuby rows (natives.c) have no generated shim (the embedder provides theirs), so they are not here.
#
#   tests/mrbbc/lower/untyped/link.sh
set -u
root=$(cd "$(dirname "$0")/../../../.." && pwd)
here=$root/tests/mrbbc/lower/untyped
rt=$root/tests/mrbbc/runtime
compat=$rt/mruby_compat
work=${TMPDIR:-/tmp}/mrbbc-untyped-link.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
MRBC=${MRBC:-$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb}
if [ ! -x "$MRBC" ]; then
  echo "mrbbc-untyped-link: skipped (needs mrbc at $MRBC)"
  exit 77
fi
cc=${CC:-cc}
cxx=${CXX:-c++}
bash "$root/tests/mrbbc/lower/build_lower.sh" "$work/mrbbc_lower" || exit 1
ruby "$root/tests/mrbbc/runtime/cruby_compat/gen_names.rb" --table "$here/natives.c" "$here/natives_mrb.c" > "$work/untyped.tsv" || exit 1
ruby "$root/tests/mrbbc/runtime/cruby_compat/gen_names.rb" "$here/natives.c" "$here/natives_mrb.c" > "$work/names.txt" || exit 1
mkdir -p "$work/shims" "$work/presym"
ruby "$root/tests/mrbbc/runtime/cruby_compat/gen_names.rb" --shims "$work/shims" "$work/untyped.tsv" || exit 1
ruby "$rt/mruby_compat/gen_presym.rb" "$work/presym/nfcx_presym.h" "$here" > /dev/null || exit 1
# the emitted C includes the typed shims' header; this directory has no typed natives, so its table is empty
ruby "$rt/mruby_compat/gen_typed_natives.rb" "$work/typed.tsv" "$here" || exit 1
ruby "$rt/mruby_compat/gen_typed_natives.rb" --shims "$work/shims" "$work/typed.tsv" || exit 1
"$cc" -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_NO_REGEXP=1 -I"$rt" -c "$rt/mrbrt.c" -o "$work/mrbrt.o" || exit 1
"$cc" -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -I"$rt" -c "$rt/driver.c" -o "$work/driver.o" || exit 1
"$cc" -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -DMRBBC_VALUE=8 -I"$compat" -I"$work/presym" \
  -c "$here/natives_mrb.c" -o "$work/natives_mrb.o" || exit 1
"$cxx" -std=c++17 -Wall -Wextra -Werror -Wno-unused-parameter -DMRBBC_VALUE=8 -I"$compat" -I"$work/presym" -I"$work/shims" \
  -c "$work/shims/nfcx_untyped_shims.cpp" -o "$work/shims.o" || exit 1
# the C natives' API (mruby_c.h: nfcx_c_get_args and the rest) is mruby_c.cpp's
"$cxx" -std=c++17 -Wall -Wextra -Werror -Wno-unused-parameter -DMRBBC_VALUE=8 -DMRBBC_NO_REGEXP=1 -I"$compat" -I"$work/presym" \
  -c "$compat/mruby_c.cpp" -o "$work/mruby_c.o" || exit 1
fail=0
for want in "$here"/derived_*.want; do
  name=$(basename "$want" .want)
  rb=$here/$name.rb
  shims=$(sed -n 's/^# shims: \([0-9]*\).*/\1/p' "$rb" | head -n 1)
  [ "${shims:-0}" -gt 0 ] || continue
  # derived_opt also dispatches a send to a native, which this link does not register (NoMethodError): not run here
  if [ "$name" = derived_opt ]; then continue; fi
  "$MRBC" -o "$work/$name.rite" "$rb" > /dev/null 2>&1 || { echo "FAIL $name: mrbc_rb"; fail=1; continue; }
  "$work/mrbbc_lower" --value=8 --pointer=8 --native-methods="$work/names.txt" --untyped-natives="$work/untyped.tsv" \
    "$work/$name.rite" > "$work/$name.ir" 2> "$work/$name.err" || { echo "FAIL $name: lowering"; fail=1; continue; }
  ruby "$root/scripts/pathb-c-emit.rb" "$work/$name.ir" > "$work/$name.c" 2> "$work/$name.err" || { echo "FAIL $name: emitter: $(head -n 3 "$work/$name.err")"; fail=1; continue; }
  "$cc" -std=c99 -Wall -Wextra -Werror -O1 -DMRBBC_VALUE=8 -I"$rt" -I"$work/shims" -c "$work/$name.c" -o "$work/$name.o" \
    2> "$work/$name.err" || { echo "FAIL $name: cc: $(head -n 3 "$work/$name.err")"; fail=1; continue; }
  if ! "$cc" -o "$work/$name" "$work/$name.o" "$work/mrbrt.o" "$work/driver.o" "$work/natives_mrb.o" "$work/shims.o" "$work/mruby_c.o" -lm \
      2> "$work/$name.err"; then
    echo "FAIL $name: link: $(head -n 3 "$work/$name.err")"; fail=1; continue
  fi
  if ! "$work/$name" > "$work/$name.out" 2> "$work/$name.err" || ! diff -u "$want" "$work/$name.out"; then
    echo "FAIL $name: the value differs from $name.want ($(head -n 2 "$work/$name.err"))"; fail=1; continue
  fi
  echo "ok   $name (linked, $shims direct call)"
done
exit $fail
