#!/usr/bin/env bash
# Differential test of the nfcxx Lean route: each fixture is run by Lean itself (`lean --run`) and through
# scripts/lean-pathb-run.sh (LeanPathB -> lean_lower -> QBE -> cc), with the same arguments, and the two must write
# the same bytes to stdout and to stderr and end with the same status. What Lean prints is the specification; no
# expected output is kept here. Refused.lean holds programs the route must refuse at export, with the reason.
# Exit 77 (skip) when lean, lake, or ruby is not available.
set -u
src="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$src/../../.." && pwd)"
qbe=${QBE:-$(ruby "$root/scripts/pathb-cg.rb" 2>/dev/null)}
if ! command -v lean >/dev/null 2>&1 || ! command -v lake >/dev/null 2>&1 || ! command -v ruby >/dev/null 2>&1 || [ ! -x "$qbe" ]; then
  echo "SKIP tests/lean-pathb/diff: need lean, lake, and ruby"
  exit 77
fi
(cd "$root/lean" && lake build LeanPathB >/dev/null) || { echo "FAIL: lake build"; exit 1; }
export LEANPATHB_SKIP_LAKE=1
work=$(mktemp -d "${TMPDIR:-/tmp}/lean-pathb-diff-XXXXXX")
trap 'rm -rf "$work"' EXIT
fail=0
n=0

# check FIXTURE ARGS...: one run of each side.
check() {
  local fixture=$1; shift
  local tag="$fixture $*"
  n=$((n + 1))
  # From lean/, so that `lean` is the toolchain the exporter is built with.
  (cd "$root/lean" && lean --run "$src/$fixture" "$@") > "$work/want.out" 2> "$work/want.err"
  local want=$?
  if ! QBE="$qbe" bash "$root/scripts/lean-pathb-run.sh" -o "$work/prog" "$src/$fixture" main > "$work/build.log" 2>&1; then
    echo "FAIL $tag: the nfcxx route does not build it"; sed 's/^/  /' "$work/build.log" | head -20; fail=1; return
  fi
  "$work/prog" "$@" > "$work/got.out" 2> "$work/got.err"
  local got=$?
  if [ "$want" != "$got" ]; then echo "FAIL $tag: status $got, Lean's is $want"; fail=1; fi
  if ! diff "$work/want.out" "$work/got.out" > "$work/d" 2>&1; then
    echo "FAIL $tag: stdout differs (< Lean, > nfcxx)"; sed 's/^/  /' "$work/d" | head -40; fail=1
  fi
  if ! diff "$work/want.err" "$work/got.err" > "$work/d" 2>&1; then
    echo "FAIL $tag: stderr differs (< Lean, > nfcxx)"; sed 's/^/  /' "$work/d" | head -40; fail=1
  fi
}

# refused FIXTURE ENTRY REASON: the route refuses the entry at export, naming the reason, and Lean runs the fixture.
refused() {
  local fixture=$1 entry=$2 reason=$3
  local tag="$fixture $entry"
  n=$((n + 1))
  if ! (cd "$root/lean" && lean --run "$src/$fixture" 3) > "$work/want.out" 2> "$work/want.err"; then
    echo "FAIL $tag: Lean does not run the fixture"; sed 's/^/  /' "$work/want.err" | head -20; fail=1; return
  fi
  if QBE="$qbe" bash "$root/scripts/lean-pathb-run.sh" -o "$work/prog" "$src/$fixture" "$entry" > "$work/build.log" 2>&1; then
    echo "FAIL $tag: the nfcxx route builds it (expected a refusal: $reason)"; fail=1; return
  fi
  if ! grep -q "refused: .*$reason" "$work/build.log"; then
    echo "FAIL $tag: refused, but not for: $reason"; sed 's/^/  /' "$work/build.log" | head -20; fail=1
  fi
}

check Show.lean 998
check Show.lean 5000
check Show.lean 4
refused Refused.lean mainExcept "the Monad dictionary of Except/Option is passed to twice"
refused Refused.lean mainOption "the Monad dictionary of Except/Option is passed to twice"

if [ "$fail" != 0 ]; then
  echo "FAIL tests/lean-pathb/diff"
  exit 1
fi
echo "PASS tests/lean-pathb/diff ($n runs: the output agrees with Lean, or the refusal is the expected one)"
