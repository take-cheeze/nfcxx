#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
cases="$root/tests/pathb-proof/cases"
prover="$root/scripts/pathb-proof"
pathbcc="$root/scripts/pathb-cc.rb"

export PATH="$HOME/.elan/bin:$PATH"
if [ ! -x "$root/build/pathb/cmake/bin/cpfe" ]; then
  echo "pathb-proof tests skipped (need build/pathb/cmake/bin/cpfe)"
  exit 77
fi
has_lean=0
if command -v lake >/dev/null 2>&1; then
  has_lean=1
fi

pass=0
fail=0

check_case() {
  local name=$1
  local expect_rc=$2
  local expect_pat=$3
  shift 3
  local out rc
  set +e
  out=$("$prover" "$@" 2>&1)
  rc=$?
  set -e
  if [ "$rc" -ne "$expect_rc" ]; then
    echo "FAIL $name: expected exit $expect_rc, got $rc"
    echo "$out"
    fail=$((fail + 1))
    return
  fi
  if [ -n "$expect_pat" ] && ! echo "$out" | grep -qE "$expect_pat"; then
    echo "FAIL $name: output missing /$expect_pat/"
    echo "$out"
    fail=$((fail + 1))
    return
  fi
  echo "pass $name"
  pass=$((pass + 1))
}

# 1. Integer arithmetic & C++17 vs C++20 shift
check_case "pointer_true_ref" 0 "proved" "$cases/pointer_writes.cpp" --only=true_ref
check_case "pointer_false_ref" 1 "postcondition" "$cases/pointer_writes.cpp" --only=false_ref
check_case "pointer_true_ptr" 0 "proved" "$cases/pointer_writes.cpp" --only=true_ptr
check_case "pointer_false_ptr" 1 "postcondition" "$cases/pointer_writes.cpp" --only=false_ptr
check_case "pointer_true_member" 0 "proved" "$cases/pointer_writes.cpp" --only=true_member
check_case "pointer_false_member" 1 "postcondition" "$cases/pointer_writes.cpp" --only=false_member
check_case "pointer_true_other_member" 0 "proved" "$cases/pointer_writes.cpp" --only=true_other_member
check_case "pointer_false_either" 1 "postcondition" "$cases/pointer_writes.cpp" --only=false_either
check_case "pointer_false_indirect" 1 "postcondition" "$cases/pointer_writes.cpp" --only=false_indirect
check_case "pointer_false_alias" 1 "postcondition" "$cases/pointer_writes.cpp" --only=false_alias
check_case "pointer_true_one_param" 0 "proved" "$cases/pointer_writes.cpp" --only=true_one_param
check_case "pointer_false_copy" 1 "postcondition" "$cases/pointer_writes.cpp" --only=false_copy
check_case "midpoint_safe" 0 "proved" "$cases/integer.cpp" --only=midpoint_safe
check_case "midpoint_naive" 1 "signed integer overflow" "$cases/integer.cpp" --only=midpoint_naive
check_case "shift_cpp17" 1 "left shift of negative value" "$cases/integer.cpp" --only=shift_left --std=c++17
check_case "shift_cpp20" 0 "proved" "$cases/integer.cpp" --only=shift_left --std=c++20

# 2. Loop invariants & recursion termination (total correctness)
check_case "loop_and_rec" 0 "total correctness" "$cases/loop_rec.cpp"

# 3. Contracts & frame conditions
check_case "frame_ok" 0 "proved" "$cases/contract_frame.cpp" --only=use_written,use_untouched,keeps_tail
check_case "frame_forgets_prefix" 1 "postcondition" "$cases/contract_frame.cpp" --only=forgets_prefix

# 4. Concurrency: mutexes, data race, deadlock cycle
check_case "concurrency_good" 0 "proved" "$cases/concurrency.cpp" --only=good --all
check_case "concurrency_forgot" 1 "forgotten lock release" "$cases/concurrency.cpp" --only=forgot --all
check_case "concurrency_race" 1 "data race" "$cases/concurrency.cpp" --only=racy_read --all
check_case "concurrency_deadlock" 1 "deadlock: the acquisition order has a cycle" "$cases/concurrency.cpp" --only=order_ab,order_ba --all

# 5. Stdlib, optional, vector, invalidation, noexcept
check_case "opt_checked" 0 "proved" "$cases/stdlib_safety.cpp" --only=opt_checked --all
check_case "opt_unchecked" 1 "engaged this" "$cases/stdlib_safety.cpp" --only=opt_unchecked --all
check_case "vec_checked" 0 "proved" "$cases/stdlib_safety.cpp" --only=vec_checked --all
check_case "vec_unchecked" 1 "arg1 < size this" "$cases/stdlib_safety.cpp" --only=vec_unchecked --all
check_case "ref_invalidation" 1 "invalidated reference" "$cases/stdlib_safety.cpp" --only=dangling_ref --all
check_case "noexcept_escape" 1 "escapes noexcept function" "$cases/stdlib_safety.cpp" --only=safe_at_noexcept --all

# 6. In-source contracts & pathb-cc.rb --proof-gate / --proof integration
check_case "in_source" 0 "proved" "$cases/in_source.cpp"

tmpobj=$(mktemp --suffix=.o)
trap 'rm -f "$tmpobj"' EXIT
if ruby "$pathbcc" --proof-gate "$cases/in_source.cpp" >/dev/null 2>&1; then
  echo "pass pathb_cc_proof_gate"
  pass=$((pass + 1))
else
  echo "FAIL pathb_cc_proof_gate"
  fail=$((fail + 1))
fi

if ruby "$pathbcc" --proof "$cases/in_source.cpp" -o "$tmpobj" >/dev/null 2>&1 && [ -s "$tmpobj" ]; then
  echo "pass pathb_cc_proof_compile"
  pass=$((pass + 1))
else
  echo "FAIL pathb_cc_proof_compile"
  fail=$((fail + 1))
fi

# 7. Lean 4 kernel proof verification (opt-in backend)
if [ "$has_lean" -eq 1 ]; then
  check_case "lean_kernel_in_source" 0 "proved \(Lean 4\)" "$cases/in_source.cpp" --lean-kernel
  check_case "lean_kernel_midpoint_safe" 0 "proved \(Lean 4\)" "$cases/integer.cpp" --only=midpoint_safe --lean-kernel
  if ruby "$pathbcc" --proof-gate --proof-lean-kernel "$cases/in_source.cpp" >/dev/null 2>&1; then
    echo "pass pathb_cc_proof_lean_kernel"
    pass=$((pass + 1))
  else
    echo "FAIL pathb_cc_proof_lean_kernel"
    fail=$((fail + 1))
  fi
else
  echo "skip lean_kernel_* (Lean 4 lake not found)"
fi

# 8. Self-hosted prover explicitly verified with no Lean/Lake in PATH
if env PATH="/usr/local/bin:/usr/bin:/bin" "$prover" "$cases/in_source.cpp" --self-hosted 2>&1 | grep -qE "proved \(self-hosted\)"; then
  echo "pass self_hosted_no_lean_in_path"
  pass=$((pass + 1))
else
  echo "FAIL self_hosted_no_lean_in_path"
  fail=$((fail + 1))
fi

# 9. Self-hosted prover unit tests (udiv/urem, int parity, arrays, BV, FP)
if env PATH="/usr/local/bin:/usr/bin:/bin" ruby "$root/tests/pathb-proof/test_self_prover.rb" >/dev/null 2>&1; then
  echo "pass self_prover_units"
  pass=$((pass + 1))
else
  echo "FAIL self_prover_units"
  env PATH="/usr/local/bin:/usr/bin:/bin" ruby "$root/tests/pathb-proof/test_self_prover.rb" || true
  fail=$((fail + 1))
fi

# 10. Upstream proof_cpp features: in-body proof_assert/proof_assume & memcpy overlap
check_case "assert_assume_ok" 0 "proved" "$cases/assert_assume.cpp" --only=assert_ok --all
check_case "assert_assume_bad" 1 "proof_assert" "$cases/assert_assume.cpp" --only=assert_bad --all
check_case "memcpy_disjoint" 0 "proved" "$cases/memcpy_overlap.cpp" --only=copy_disjoint --all
check_case "memcpy_overlap" 1 "overlapping memcpy" "$cases/memcpy_overlap.cpp" --only=copy_overlap --all
check_case "memcpy_distinct_locals" 0 "proved" "$cases/memcpy_overlap.cpp" --only=copy_distinct_locals --all

# 11. Upstream proof_cpp feature: use-after-move detection (25-move/after_move)
check_case "use_after_move_bad" 1 "use after move" "$cases/use_after_move.cpp" --only=use_after_move_bad --all
check_case "use_after_move_reassign_ok" 0 "proved" "$cases/use_after_move.cpp" --only=use_after_move_reassign_ok --all

echo "passed $pass, failed $fail"
[ "$fail" -eq 0 ]
