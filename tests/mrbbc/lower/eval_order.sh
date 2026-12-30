#!/usr/bin/env bash
# EVAL_ORDER: the IR mrbbc_lower writes is the same whichever compiler built it (docs/notes/mrbbc-pathb.md, the row of
# mrb_lower.cpp). C++ leaves the order of a call's arguments and of the operands of `+` to the compiler, and gcc and clang
# take opposite ones; an expression that called two of the helpers that number things (symbol_data, send_ic, Ctx::fresh,
# ...) gave a clang build other symbol items, cells and temporaries. Such calls are made one by one into locals, in the
# order gcc had.
#
# This builds the lowerer with c++ (gcc; tests/mrbbc/lower/build_lower.sh) and with clang++ (-O0: the order does not
# depend on the optimization, and the build takes half a minute), lowers the programs below with both, as a closed world
# and with --sym-names (the names as strings: a name's item shows at each use), and compares the IR, the diagnostics and
# the exit status. The programs are those of lower/*.rb that between them reach every expression that was reordered and
# that this suite's programs reach at all. EVAL_ORDER_ONLY=PATTERN lowers the programs of lower/, lower/rterr and
# lower/err whose name matches the shell pattern instead ('*': all of them, about eleven minutes).
#
#   bundle exec tests/mrbbc/lower/eval_order.sh
# Does nothing (exit 0, no output) without clang++, or where c++ is clang itself.
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
src=$root/tools/mrbbc
dir=$root/tests/mrbbc/lower
command -v clang++ > /dev/null 2>&1 || exit 0
c++ --version 2> /dev/null | grep -qi clang && exit 0
programs=(cmp_direct compact_sends const_final kernel_p_method packed_atomic_mixed sclass_body_more send_own_method
  setconst_block spec_arg_types static_proc_no_block stdio_tee super_module_path user_parameters verified_direct)

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$dir/build_lower.sh" "$work/lower" || { echo "mrbbc-eval-order: FAILED (the lowerer does not build)"; exit 1; }
clang++ -std=c++17 -O0 -Wall -Wextra -Werror -Wno-missing-braces -I"$src" -o "$work/lower_clang" \
  "$src/mrb_rite.cpp" "$src/mrb_lower.cpp" "$src/mrbbc_lower_main.cpp" ||
  { echo "mrbbc-eval-order: FAILED (the lowerer does not build with clang++)"; exit 1; }

MRBC=${MRBC:-$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb}
export MRBC_FALLBACK=${MRBC_FALLBACK:-/nonexistent}
files=()
if [ -n "${EVAL_ORDER_ONLY:-}" ]; then
  for rb in "$dir"/*.rb "$dir"/rterr/*.rb "$dir"/err/*.rb; do
    # shellcheck disable=SC2254
    case $(basename "$rb" .rb) in $EVAL_ORDER_ONLY) files+=("$rb") ;; esac
  done
else
  for p in "${programs[@]}"; do files+=("$dir/$p.rb"); done
fi
fail=0
n=0
for rb in "${files[@]}"; do
  base=$(basename "$rb" .rb)
  "$MRBC" -o "$work/p.rite" "$rb" > /dev/null 2>&1 || { echo "FAIL $base: mrbc refused the program"; fail=1; continue; }
  flags=
  [ -f "${rb%.rb}.flags" ] && flags=$(cat "${rb%.rb}.flags")
  for form in --pointer=8 --sym-names; do
    # shellcheck disable=SC2086
    "$work/lower" --value=8 $form $flags "$work/p.rite" > "$work/a.ir" 2> "$work/a.err"
    a=$?
    # shellcheck disable=SC2086
    "$work/lower_clang" --value=8 $form $flags "$work/p.rite" > "$work/b.ir" 2> "$work/b.err"
    b=$?
    if [ "$a" != "$b" ] || ! cmp -s "$work/a.ir" "$work/b.ir" || ! cmp -s "$work/a.err" "$work/b.err"; then
      echo "FAIL $base ($form): the lowerer built with clang++ writes another IR (exit $a and $b)"
      diff "$work/a.ir" "$work/b.ir" | head -n 4 | cut -c1-200
      fail=1
    fi
  done
  n=$((n + 1))
done
if [ "$fail" != 0 ]; then
  echo "mrbbc-eval-order: FAILED"
  exit 1
fi
echo "mrbbc-eval-order: $n programs lower to the same IR with the lowerer built by c++ and by clang++"
