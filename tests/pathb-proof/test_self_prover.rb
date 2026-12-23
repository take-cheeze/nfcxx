#!/usr/bin/env ruby
# Unit tests for tools/pathb-proof/lib/self_prover.rb (no cpfe, no Lean, no Z3).
$LOAD_PATH.unshift(File.expand_path("../../tools/pathb-proof/lib", __dir__))
require "self_prover"

include PathbProof::SymExpr

FakeFunc = Struct.new(:name, :demangled, :params)
FakeOb = Struct.new(:path_cond, :condition, :prefer_int, :kind, :message, :loc)

def check_ob(name, path_cond, condition, expect_status, params: [], prefer_int: false)
  func = FakeFunc.new(name, name, params)
  ob = FakeOb.new(path_cond, condition, prefer_int, "test", name, nil)
  res = PathbProof::SelfProver.solve_obligations_self([[func, [ob]]])[0]
  status, ce = res
  if status != expect_status
    warn "FAIL #{name}: expected #{expect_status}, got #{status} (ce=#{ce.inspect})"
    exit 1
  end
  puts "pass #{name} (#{status}#{ce.empty? ? '' : ", ce=#{ce.inspect}"})"
end

x = SVar.new("x", "int", 32, true)
y = SVar.new("y", "int", 32, true)
u = SVar.new("u", "int", 32, false)
arr = SArrayVar.new("a", 32)
fresh = SArrayVar.new("fresh", 32)

# 1. udiv / urem positive constant divisor
check_ob(
  "udiv_urem_identity",
  [],
  SBinOp.new("eq",
             SBinOp.new("add",
                        SBinOp.new("mul", SBVVal.new(8, 64), SBinOp.new("udiv", u, SBVVal.new(8, 32), 32), 64),
                        SBinOp.new("urem", u, SBVVal.new(8, 32), 32), 64),
             u, 1),
  "proved"
)
check_ob(
  "urem_range_ok",
  [],
  SBinOp.new("sle", SBinOp.new("urem", u, SBVVal.new(10, 32), 32), SBVVal.new(9, 32), 1),
  "proved"
)
check_ob(
  "urem_range_bad",
  [],
  SBinOp.new("sle", SBinOp.new("urem", u, SBVVal.new(10, 32), 32), SBVVal.new(8, 32), 1),
  "refuted"
)

# 2. Integer-gap parity contradiction (rational-feasible, integer-infeasible):
#    2*x + 1 == 2*y cannot hold for integers x, y -> False must be proved.
#    Note: `lin_gcd_normalize` divides coefficients by 2 and rounds constant up/down:
#    2*x - 2*y + 1 <= 0  => x - y + 1 <= 0  => x <= y - 1
#    -2*x + 2*y - 1 <= 0 => -x + y <= 0     => x >= y
#    Together they immediately contradict over integers!
check_ob(
  "int_parity_unsat",
  [SBinOp.new("eq",
              SBinOp.new("add", SBinOp.new("mul", SBVVal.new(2, 64), x, 64), SBVVal.new(1, 64), 64),
              SBinOp.new("mul", SBVVal.new(2, 64), y, 64), 1)],
  SBoolVal.new(false),
  "proved"
)

# 3. Array store + arrayRangeHavoc outside frame
hav = SArrayRangeHavoc.new(arr, fresh, SBVVal.new(10, 32), SBVVal.new(20, 32))
check_ob(
  "array_havoc_outside",
  [SBinOp.new("slt", x, SBVVal.new(10, 32), 1)],
  SBinOp.new("eq", SArraySelect.new(hav, x), SArraySelect.new(arr, x), 1),
  "proved"
)
st = SArrayStore.new(arr, SBVVal.new(3, 32), SBVVal.new(42, 32))
check_ob(
  "array_store_read_same",
  [],
  SBinOp.new("eq", SArraySelect.new(st, SBVVal.new(3, 32)), SBVVal.new(42, 32), 1),
  "proved"
)

# 4. Bit-vector bitwise identity & counterexample
xb = SVar.new("xb", "int", 8, false)
check_ob(
  "bv_xor_self_zero",
  [],
  SBinOp.new("eq", SBinOp.new("bxor", xb, xb, 8), SBVVal.new(0, 8), 1),
  "proved"
)
check_ob(
  "bv_and_ne_zero_refuted",
  [],
  SBinOp.new("ne", SBinOp.new("band", xb, SBVVal.new(0x0F, 8), 8), SBVVal.new(0x05, 8), 1),
  "refuted"
)

# 5. Abstract FP NaN/Inf/Zero model
fx = SVar.new("fx", "fp", 64, false)
fy = SVar.new("fy", "fp", 64, false)
check_ob(
  "fp_div_finite_nonzero_no_nan",
  [
    SUnOp.new("fp_isfinite", fx, 1),
    SUnOp.new("fp_isfinite", fy, 1),
    SBinOp.new("fne", fy, SFPVal.new(0.0, 64), 1)
  ],
  SUnOp.new("not", SUnOp.new("fp_isnan", SBinOp.new("fdiv", fx, fy, 64), 1), 1),
  "proved"
)
check_ob(
  "fp_div_unconstrained_nan",
  [],
  SUnOp.new("not", SUnOp.new("fp_isnan", SBinOp.new("fdiv", fx, fy, 64), 1), 1),
  "refuted"
)


# 6. Counterexample self-verification
v_ok = PathbProof::SelfProver.verify_lia_counterexample(
  [SBinOp.new("sge", x, SBVVal.new(0, 32), 1)],
  SBinOp.new("sgt", x, SBVVal.new(0, 32), 1),
  {"x" => "0"}
)
v_bad = PathbProof::SelfProver.verify_lia_counterexample(
  [SBinOp.new("sge", x, SBVVal.new(0, 32), 1)],
  SBinOp.new("sgt", x, SBVVal.new(0, 32), 1),
  {"x" => "5"}
)
raise "verify_lia_counterexample valid failed: #{v_ok}" unless v_ok == :valid
raise "verify_lia_counterexample invalid failed: #{v_bad}" unless v_bad == :invalid
puts "pass verify_lia_counterexample (valid & invalid caught)"

puts "self_prover unit tests: all passed"
