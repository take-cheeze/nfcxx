#!/usr/bin/env bash
# The ONNX nodes lean/Autograd/Emit.lean writes for a gradient, run and compared with the instructions of the proved
# sweep they are written from (lean/AutogradCheck.lean), on every case in cases/.
#
# The .want files hold the emitter to what it printed when they were written; this holds what it prints to the
# gradient `backward_correct` is about. A case with an `emit` line and an answer must be checked, not skipped.
#
# Exit 77 (skip) when lean or lake is not available.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
if ! command -v lean >/dev/null 2>&1 || ! command -v lake >/dev/null 2>&1; then
  echo "SKIP tests/lean-pathb/autograd/nodes: need lean and lake"
  exit 77
fi
(cd "$root/lean" && lake build onnx_autograd_check >/dev/null) || { echo "FAIL: lake build onnx_autograd_check"; exit 1; }
cd "$here/cases" || exit 1
out=$("$root/lean/.lake/build/bin/onnx_autograd_check" *.txt)
status=$?
fail=0
printf '%s\n' "$out" | grep '^FAIL' && fail=1
[ "$status" = 0 ] || fail=1
checked=0
for f in *.txt; do
  grep -q '^emit ' "$f" || continue
  case "$(tail -n 1 "${f%.txt}.want")" in "exit 0") ;; *) continue ;; esac
  if printf '%s\n' "$out" | grep -q "^ok $f: "; then
    checked=$((checked + 1))
  else
    echo "FAIL $f: has an answer in ONNX nodes that was not checked"
    printf '%s\n' "$out" | grep " $f: "
    fail=1
  fi
done
[ "$checked" -gt 0 ] || { echo "FAIL: no case was checked"; fail=1; }
if [ "$fail" = 0 ]; then
  echo "PASS tests/lean-pathb/autograd/nodes: the nodes of $checked cases compute the proved gradient"
else
  echo "FAIL tests/lean-pathb/autograd/nodes"
  exit 1
fi
