#!/usr/bin/env bash
# Untyped direct sends (mrbbc_lower --untyped-natives; mrb_lower.cpp's untyped_direct_prepare): a send the facts prove to an
# untyped native's owner (or an unproven receiver, when the table has one row of the name and no typed row has it) calls the
# row's entry point, nfcx_shim_<symbol>, with the boxed argument registers, guarded by the owner's class word when the receiver
# is not proven. The table comes from gen_names.rb --table natives.c natives_mrb.c: the CRuby rows (arity only), and the mruby
# rows whose mrb_get_args format gives parameter types (derived_*.rb: a typed row is called only when each argument's fact is
# its type; a refused one, a rest or block format or a registration that disagrees, has no row and dispatches).
# NAME.rb's "# shims: N" line is its number of such calls in the IR; NAME.want is the value CRuby 3.3 gives the program with
# natives_cruby.rb loaded (the natives' Ruby stand-ins).
# Only the IR is checked here: nfcx_shim_<symbol> is the embedding's entry (no runtime is built in this check), so the lowered
# code is not linked or run. Without --untyped-natives (names only, --native-methods) no send is direct.
#
#   tests/mrbbc/lower/untyped/run.sh
set -u
root=$(cd "$(dirname "$0")/../../../.." && pwd)
here=$root/tests/mrbbc/lower/untyped
work=${TMPDIR:-/tmp}/mrbbc-untyped.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
MRBC=${MRBC:-$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb}
if [ ! -x "$MRBC" ]; then
  echo "mrbbc-untyped: skipped (needs mrbc at $MRBC)"
  exit 77
fi
bash "$root/tests/mrbbc/lower/build_lower.sh" "$work/mrbbc_lower" || exit 1
ruby "$root/tests/mrbbc/runtime/cruby_compat/gen_names.rb" --table "$here/natives.c" "$here/natives_mrb.c" > "$work/untyped.tsv" || exit 1
ruby "$root/tests/mrbbc/runtime/cruby_compat/gen_names.rb" "$here/natives.c" "$here/natives_mrb.c" > "$work/names.txt" || exit 1
fail=0
for rb in "$here"/*.rb; do
  name=$(basename "$rb" .rb)
  [ "$name" = natives_cruby ] && continue
  want=$(sed -n 's/^# shims: \([0-9]*\).*/\1/p' "$rb" | head -n 1)
  "$MRBC" -o "$work/$name.rite" "$rb" > /dev/null 2>&1 || { echo "FAIL $name: mrbc_rb could not compile it"; fail=1; continue; }
  if ! "$work/mrbbc_lower" --value=8 --pointer=8 --native-methods="$work/names.txt" --untyped-natives="$work/untyped.tsv" \
      "$work/$name.rite" > "$work/$name.ir" 2> "$work/$name.err"; then
    echo "FAIL $name: lowering: $(head -n 3 "$work/$name.err")"; fail=1; continue
  fi
  got=$(grep -c 'nfcx_shim_' "$work/$name.ir" || true)
  if [ "$got" != "$want" ]; then
    echo "FAIL $name: $got direct calls, expected $want"; fail=1; continue
  fi
  case $name in
    private_native|wrong_arity|visibility_changed|derived_ii_float|derived_float|derived_spread|derived_block|derived_mismatch)
      # the refused send is dispatched: its native hook call stays in the IR
      if ! grep -q 'mrbbc_native_user_call' "$work/$name.ir"; then
        echo "FAIL $name: the refused send is not dispatched (no mrbbc_native_user_call)"; fail=1; continue
      fi ;;
  esac
  if [ -f "$here/$name.want" ]; then
    value=$(ruby -e 'require ARGV[0]; p eval(File.read(ARGV[1]))' "$here/natives_cruby.rb" "$rb" 2>&1)
    if [ "$value" != "$(cat "$here/$name.want")" ]; then
      echo "FAIL $name: CRuby gives $value, expected $(cat "$here/$name.want")"; fail=1; continue
    fi
  fi
  echo "ok   $name ($got direct calls)"
done
# names only: the same program with --native-method (no table) dispatches its native sends
"$MRBC" -o "$work/names.rite" "$here/proven_native.rb" > /dev/null 2>&1 || { echo "FAIL names-only: mrbc_rb"; exit 1; }
names=$("$work/mrbbc_lower" --value=8 --pointer=8 --native-method=dot --native-method=len \
  "$work/names.rite" 2> /dev/null | grep -c 'nfcx_shim_' || true)
if [ "$names" != 0 ]; then
  echo "FAIL names-only: $names direct calls without --untyped-natives (0 expected)"; fail=1
else
  echo "ok   names-only (0 direct calls without the table)"
fi
exit $fail
