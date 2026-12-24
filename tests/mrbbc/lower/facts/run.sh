#!/usr/bin/env bash
# The receiver facts of the lowering (type_facts, type_class_prepare): each program's sends, with the kind of value its
# receiver is proved to hold (mrbbc_lower --report-facts). NAME.facts next to a program is the expected report; the
# programs test what is recorded (an instance of a class, a class object, a bool) and what is not (an unproven receiver,
# a constant the program assigns, a program that rebinds methods, call facts' narrowed receiver). Rewrite a .facts only after checking the change by hand.
#
#   tests/mrbbc/lower/facts/run.sh
set -u
root=$(cd "$(dirname "$0")/../../../.." && pwd)
here=$root/tests/mrbbc/lower/facts
work=${TMPDIR:-/tmp}/mrbbc-facts.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
MRBC=${MRBC:-$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb}
if [ ! -x "$MRBC" ]; then
  echo "mrbbc-facts: skipped (needs mrbc at $MRBC)"
  exit 77
fi
bash "$root/tests/mrbbc/lower/build_lower.sh" "$work/mrbbc_lower" || exit 1
fail=0
# self_is_object's list of the runtime's classes holds every class builtin_cls makes
sed -n '/^const std::set<std::string> kRuntimeClasses/,/};/p' "$root/tools/mrbbc/mrb_lower_passes.hpp" > "$work/runtime_classes"
builtin=$(sed -n '/names\[BC_COUNT\] = {/,/};/p' "$root/tests/mrbbc/runtime/mrbrt.c" | grep -o '"[A-Za-z:]*"' | tr -d '"' | sed 's/::.*//' | sort -u)
[ "$(echo "$builtin" | wc -l)" -gt 50 ] || { echo "FAIL kRuntimeClasses: builtin_cls's names were not found in mrbrt.c"; fail=1; }
for name in $builtin; do
  grep -q "\"$name\"" "$work/runtime_classes" || { echo "FAIL kRuntimeClasses: it lacks $name"; fail=1; }
done
for rb in "$here"/*.rb; do
  name=$(basename "$rb" .rb)
  "$MRBC" -o "$work/$name.rite" "$rb" > /dev/null 2>&1 || { echo "FAIL $name: mrbc_rb could not compile it"; fail=1; continue; }
  flags=$(cat "$here/$name.flags" 2> /dev/null || true)  # NAME.flags: more mrbbc_lower options
  off=$(cat "$here/$name.off" 2> /dev/null || true)  # NAME.off: rules the lowering turns off
  case ",$off," in
    *,call_facts,*) flags="$flags --no-call-facts" ;;
  esac
  case ",$off," in
    *,static_dynamic_sends,*) flags="$flags --no-static-dynamic-sends" ;;
  esac
  # shellcheck disable=SC2086
  if ! "$work/mrbbc_lower" --report-facts $flags "$work/$name.rite" > "$work/$name.out" 2> "$work/$name.err"; then
    echo "FAIL $name: --report-facts exited with an error"; cat "$work/$name.err"; fail=1; continue
  fi
  if ! diff -u "$here/$name.facts" "$work/$name.out"; then
    echo "FAIL $name: the facts differ from $name.facts"; fail=1
  else
    echo "ok   $name"
  fi
done
exit $fail
