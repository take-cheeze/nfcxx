#!/usr/bin/env bash
# Self-hosting the Lean side of nfcxx: lean/Main.lean (the nfcxx_ir checker, with all of lean/NfcxxIR, whose proofs
# Lean's kernel checks while it is exported) is compiled by nfcxx's own pipeline, LeanPathB -> lean_lower ->
# pathb-qbe-emit.rb -> QBE -> cc, and must behave exactly like the nfcxx_ir that lake builds with Lean's C backend.
#
# Every command of the tool runs on both binaries over the same inputs, and stdout, stderr and the exit status must be
# identical: check, ast, roundtrip and print over every golden in tests/pathb-ir; check over the malformed inputs of
# lean/tests/bad; run over every function in lean/tests/sem; and the usage errors and a missing file.
#
#   SELFHOST_QUICK=1   only the 20 smallest goldens (the default runs all of them)
#   SELFHOST_KEEP=DIR  keep the self-hosted binary as DIR/nfcxx_ir
#   SELFHOST_TIME=1    also time `check` over every golden with both binaries (best of 3)
#
# Exit 77 (skip) when lean, lake, ruby, or QBE is not available.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
qbe=${QBE:-}
[ -n "$qbe" ] || for c in "$root/build/qbe/qbe" "$root/3rd/qbe/qbe"; do [ -x "$c" ] && { qbe=$c; break; }; done
if ! command -v lean >/dev/null 2>&1 || ! command -v lake >/dev/null 2>&1 || ! command -v ruby >/dev/null 2>&1 ||
   [ -z "$qbe" ] || [ ! -x "$qbe" ]; then
  echo "SKIP tests/lean-pathb/selfhost: need lean, lake, ruby, and QBE"
  exit 77
fi
(cd "$root/lean" && lake build NfcxxIR LeanPathB nfcxx_ir >/dev/null) || { echo "FAIL: lake build"; exit 1; }
ref="$root/lean/.lake/build/bin/nfcxx_ir"

work=$(mktemp -d "${TMPDIR:-/tmp}/lean-pathb-selfhost-XXXXXX")
trap 'rm -rf "$work"' EXIT
self="$work/nfcxx_ir"
if ! QBE="$qbe" LEANPATHB_SKIP_LAKE=1 bash "$root/scripts/lean-pathb-run.sh" -o "$self" "$root/lean/Main.lean" main \
     >"$work/build.log" 2>&1; then
  cat "$work/build.log"
  echo "FAIL: building the self-hosted nfcxx_ir"
  exit 1
fi
[ -n "${SELFHOST_KEEP:-}" ] && cp "$self" "$SELFHOST_KEEP/nfcxx_ir"

cd "$root" || exit 1
if [ "${SELFHOST_QUICK:-0}" = 1 ]; then
  goldens=$(ls -S tests/pathb-ir/*.ir | tail -n 20)
else
  goldens=$(ls tests/pathb-ir/*.ir)
fi
n=0
bad=0
same() {
  local a b
  a=$("$ref" "$@" 2>&1; echo "exit $?")
  b=$("$self" "$@" 2>&1; echo "exit $?")
  n=$((n + 1))
  if [ "$a" != "$b" ]; then
    bad=$((bad + 1))
    echo "FAIL nfcxx_ir $*"
    diff <(printf '%s\n' "$a") <(printf '%s\n' "$b") | head -n 8
  fi
}
for f in $goldens; do
  same check "$f"
  same ast "$f"
  same roundtrip "$f"
  same print "$f"
done
for f in lean/tests/bad/*.ir; do same check "$f"; done
for f in lean/tests/sem/*.ir; do same run "$f" main; done
same
same check
same ast
same run tests/lean-pathb/selfhost/no-such-file.ir main
same check tests/lean-pathb/selfhost/no-such-file.ir

if [ "${SELFHOST_TIME:-0}" = 1 ]; then
  best() {
    local b=999999 t s e
    for _ in 1 2 3; do
      s=$(date +%s%N)
      "$@" >/dev/null 2>&1
      e=$(date +%s%N)
      t=$(((e - s) / 1000000))
      [ "$t" -lt "$b" ] && b=$t
    done
    echo "$b"
  }
  echo "check over $(echo "$goldens" | wc -w) goldens: lake $(best "$ref" check $goldens) ms," \
       "self-hosted $(best "$self" check $goldens) ms"
fi

if [ "$bad" -ne 0 ]; then
  echo "lean-pathb/selfhost: $bad of $n runs differ"
  exit 1
fi
echo "lean-pathb/selfhost: nfcxx_ir built by nfcxx matches the lake build on $n runs"
