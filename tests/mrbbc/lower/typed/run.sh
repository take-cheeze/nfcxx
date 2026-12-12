#!/usr/bin/env bash
# Typed direct sends (mrbbc_lower --typed-direct-natives; mrb_lower.cpp's typed_direct_prepare and emit_typed_direct): a send
# the facts prove calls its typed native's C entry point, nfcx_shim_<symbol> (gen_typed_natives.rb --shims), with the arguments
# unboxed. NAME.rb's "# shims: N" line is its number of such calls in the IR; a case with NAME.want also runs: the program is
# emitted as C (scripts/pathb-c-emit.rb), linked with the runtime, the generated shims and bodies.cpp, and its value must be
# the .want. The bodies run with no native gem registered, so only a case whose method the program defines (redefined.rb) runs
# a dispatched send; the wrong-type and unproven cases check the IR alone (a dispatched send to a native raises the boxed
# wrapper's TypeError, covered by tests/mrbbc/runtime/mruby_compat/test/run_native_gem.sh).
#
#   tests/mrbbc/lower/typed/run.sh
set -u
root=$(cd "$(dirname "$0")/../../../.." && pwd)
here=$root/tests/mrbbc/lower/typed
rt=$root/tests/mrbbc/runtime
compat=$rt/mruby_compat
work=${TMPDIR:-/tmp}/mrbbc-typed.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
MRBC=${MRBC:-$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb}
if [ ! -x "$MRBC" ]; then
  echo "mrbbc-typed: skipped (needs mrbc at $MRBC)"
  exit 77
fi
cc=${CC:-cc}
cxx=${CXX:-c++}
bash "$root/tests/mrbbc/lower/build_lower.sh" "$work/mrbbc_lower" || exit 1
ruby "$compat/gen_typed_natives.rb" "$work/typed.tsv" "$here" || exit 1
mkdir -p "$work/shims" "$work/presym"
ruby "$compat/gen_typed_natives.rb" --shims "$work/shims" "$work/typed.tsv" || exit 1
ruby "$rt/mruby_compat/gen_presym.rb" "$work/presym/nfcx_presym.h" "$here" > /dev/null || exit 1
# the runtime (no regexp: no case makes a Regexp), the driver, the bodies and the generated shims, built once
"$cc" -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_NO_REGEXP=1 -I"$rt" -c "$rt/mrbrt.c" -o "$work/mrbrt.o" || exit 1
"$cc" -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -I"$rt" -c "$rt/driver.c" -o "$work/driver.o" || exit 1
warn="-Wno-unused-parameter -Wno-unused-variable -Wno-unused-function"
"$cxx" -std=c++17 -Wall -Wextra $warn -Werror -DMRBBC_VALUE=8 -I"$compat" -I"$work/presym" -c "$here/bodies.cpp" -o "$work/bodies.o" || exit 1
"$cxx" -std=c++17 -Wall -Wextra $warn -Werror -DMRBBC_VALUE=8 -I"$compat" -I"$work/presym" -I"$work/shims" \
  -c "$work/shims/nfcx_typed_shims.cpp" -o "$work/glue.o" || exit 1
fail=0
for rb in "$here"/*.rb; do
  name=$(basename "$rb" .rb)
  want=$(sed -n 's/^# shims: \([0-9]*\).*/\1/p' "$rb" | head -n 1)
  "$MRBC" -o "$work/$name.rite" "$rb" > /dev/null 2>&1 || { echo "FAIL $name: mrbc_rb could not compile it"; fail=1; continue; }
  if ! "$work/mrbbc_lower" --value=8 --pointer=8 --typed-natives="$work/typed.tsv" --typed-direct-natives \
      "$work/$name.rite" > "$work/$name.ir" 2> "$work/$name.err"; then
    echo "FAIL $name: lowering: $(head -n 3 "$work/$name.err")"; fail=1; continue
  fi
  got=$(grep -c 'nfcx_shim_' "$work/$name.ir" || true)
  if [ "$got" != "$want" ]; then
    echo "FAIL $name: $got direct calls, expected $want"; fail=1; continue
  fi
  if [ ! -f "$here/$name.want" ]; then
    echo "ok   $name (IR only: $got direct calls)"; continue
  fi
  if ! ruby "$root/scripts/pathb-c-emit.rb" "$work/$name.ir" > "$work/$name.c" 2> "$work/$name.err"; then
    echo "FAIL $name: emitter: $(head -n 3 "$work/$name.err")"; fail=1; continue
  fi
  if ! "$cc" -std=c99 -Wall -Wextra -Werror -O1 -DMRBBC_VALUE=8 -I"$rt" -I"$work/shims" -c "$work/$name.c" -o "$work/$name.o" \
      2> "$work/$name.err"; then
    echo "FAIL $name: cc: $(head -n 3 "$work/$name.err")"; fail=1; continue
  fi
  if ! "$cxx" -o "$work/$name" "$work/$name.o" "$work/mrbrt.o" "$work/driver.o" "$work/bodies.o" "$work/glue.o" -lm 2> "$work/$name.err"; then
    echo "FAIL $name: link: $(head -n 3 "$work/$name.err")"; fail=1; continue
  fi
  if ! "$work/$name" > "$work/$name.out" 2> "$work/$name.err" || ! diff -u "$here/$name.want" "$work/$name.out"; then
    echo "FAIL $name: the value differs from $name.want ($(head -n 2 "$work/$name.err"))"; fail=1; continue
  fi
  echo "ok   $name"
done
exit $fail
