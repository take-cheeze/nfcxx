#!/usr/bin/env bash
# The two unproved ends of the proved autograd, run against the proved middle (lean/AutogradCheck.lean), on every
# case in cases/:
#
#   the way out  the ONNX nodes lean/Autograd/Emit.lean writes for a gradient compute what the instructions of the
#                proved sweep compute;
#   the way in   each ONNX node of the caller (an `onnx` line), run as ONNX defines it, gives what the program
#                lean/Autograd/{Onnx,Text}.lean made of it has under that name.
#
# The .want files hold the two to what they printed when the files were written; this holds them to the instructions
# `backward_correct` is about. A case with an answer in nodes must be checked, not skipped, and no node of a case with
# an answer may be left unread for want of a rule.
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
read=0
for f in *.txt; do
  grep -q '^onnx ' "$f" || continue
  case "$(tail -n 1 "${f%.txt}.want")" in "exit 0") ;; *) continue ;; esac
  if printf '%s\n' "$out" | grep -q "^read $f: "; then
    read=$((read + 1))
  else
    echo "FAIL $f: has ONNX nodes and an answer, and they were not run"
    fail=1
  fi
  if printf '%s\n' "$out" | grep "^unread $f: "; then fail=1; fi
done
[ "$checked" -gt 0 ] && [ "$read" -gt 0 ] || { echo "FAIL: no case was checked"; fail=1; }
if [ "$fail" = 0 ]; then
  echo "PASS tests/lean-pathb/autograd/nodes: the emitted nodes of $checked cases compute the proved gradient; $(printf '%s\n' "$out" | tail -n 1 | sed 's/.* skipped, \([0-9]*\) nodes read.*/\1/') nodes of $read cases are read as ONNX defines them"
else
  echo "FAIL tests/lean-pathb/autograd/nodes"
  exit 1
fi
