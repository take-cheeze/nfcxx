#!/usr/bin/env bash
# The locked theorem statements (lean/Spec/README.md).
#
# For each theorem named in lean/Spec/theorems.txt, Lean prints the statement it has now, the axioms its proof rests
# on, and a hash of the statement with nothing left implicit (tests/lean/statements/Dump.lean). The result must be
# lean/Spec/statements.txt, byte for byte: a hypothesis added to make a proof go through, a conclusion made weaker, a
# theorem turned into an axiom, or a new axiom under a proof is a difference here, even when lake still builds.
#
#   tests/lean/statements/run.sh            # compare
#   tests/lean/statements/run.sh --update   # rewrite lean/Spec/statements.txt (a change of statement: see the README)
#
# Exit 77 (skip) when lean or lake is not available.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
if ! command -v lean >/dev/null 2>&1 || ! command -v lake >/dev/null 2>&1; then
  echo "SKIP tests/lean/statements: need lean and lake"
  exit 77
fi
cd "$root/lean" || exit 2
lake build NfcxxIR Autograd Arith Vision PathBProved >/dev/null || { echo "FAIL tests/lean/statements: lake build"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/lean-statements-XXXXXX")
trap 'rm -rf "$work"' EXIT
if ! NFCXX_SPEC_LIST="$root/lean/Spec/theorems.txt" NFCXX_SPEC_OUT="$work/now" lake env lean "$here/Dump.lean" \
     > "$work/log" 2>&1 || [ ! -s "$work/now" ]; then
  cat "$work/log"; echo "FAIL tests/lean/statements: the statements could not be printed"; exit 1
fi
fail=0
# The hypotheses that nothing checks at run time can be met (lean/Spec/Witness.lean).
if ! lake env lean "$root/lean/Spec/Witness.lean" > "$work/log" 2>&1 || grep -q 'sorry' "$work/log"; then
  cat "$work/log"; echo "FAIL tests/lean/statements: lean/Spec/Witness.lean does not check"; fail=1
fi
# Nothing but a theorem, and nothing under it but the three axioms of Lean's own logic.
if grep -n '^\(missing\|AXIOM\|OPAQUE\|NOT-A-THEOREM\) ' "$work/now"; then
  echo "FAIL tests/lean/statements: the names above are not theorems"; fail=1
fi
if awk '/^(theorem|AXIOM|OPAQUE|NOT-A-THEOREM|missing) / { name = $2 }
        /^  axioms: / { line = $0; sub(/^  axioms: /, ""); gsub(/propext|Classical\.choice|Quot\.sound|none|[, ]/, "")
                        if ($0 != "") { print name ":" line; bad = 1 } }
        END { exit !bad }' "$work/now"; then
  echo "FAIL tests/lean/statements: a proof rests on more than propext, Classical.choice and Quot.sound"; fail=1
fi
if [ "${1:-}" = "--update" ]; then
  [ "$fail" = 0 ] || exit 1
  cp "$work/now" "$root/lean/Spec/statements.txt"
  echo "updated lean/Spec/statements.txt: $(grep -c '^theorem ' "$work/now") statements"
  exit 0
fi
if ! diff -u "$root/lean/Spec/statements.txt" "$work/now" > "$work/diff"; then
  cat "$work/diff"
  echo "FAIL tests/lean/statements: a locked statement changed (lean/Spec/README.md says what to do)"; fail=1
fi
[ "$fail" = 0 ] && echo "PASS tests/lean/statements: $(grep -c '^theorem ' "$work/now") statements as locked"
exit "$fail"
