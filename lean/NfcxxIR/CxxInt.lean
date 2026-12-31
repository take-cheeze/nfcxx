import NfcxxIR.Semantics

/-!
# The IR's integer operators against the C++ standard

`NfcxxIR/Semantics.lean` gives each integer operator of the Path B IR a meaning (`evalBin`, `evalUn`, `evalCmp`,
`iconv`). This file writes down what the C++ working draft says about the same operations, independently of those
definitions, and proves that the two agree: where the draft gives a value the IR gives that value, and where the draft
says the behavior is undefined the checked operators trap.

The statement of the draft's rules here is nfcxx's own, written from the draft's text; each one names its paragraph.
The idea of holding a compiler's arithmetic to a Lean statement of the draft, and the choice of paragraphs, follow
`https://github.com/robobryce/cpp-lean` (`CppStd/Expressions/Part04`); no code is taken from it.

What the draft's side is built from:
- the range of an integer type of width `N` (`Rep`, [basic.fundamental]/1-2) and congruence modulo `2^N` (`Cong`);
- Lean's own `Int.tdiv`, `Int.tmod` (truncation toward zero) and `Int.fdiv` (rounding toward negative infinity);
- `Nat.testBit` for the bits of a two's complement pattern.

What is not covered: which IR type and operator the front end picks for a C++ expression (the integral promotions and
the usual arithmetic conversions are done by EDG before the IR is written), floats, and pointers. The operands are
values of the operator's type throughout (`Rep`), which is what a well-typed IR function gives.
-/

namespace Nfcxx.IR.CxxInt

open Nfcxx.IR Nfcxx.IR.Sem

/-! ### The draft's side -/

/-- [basic.fundamental]/1-2: the values of a signed integer type of width `N` are `-2^(N-1) .. 2^(N-1)-1`, and those
of an unsigned one are `0 .. 2^N-1`. -/
def Rep (n : Nat) (signed : Bool) (v : Int) : Prop :=
  if signed then -(2 ^ (n - 1)) ≤ v ∧ v < 2 ^ (n - 1) else 0 ≤ v ∧ v < 2 ^ n

instance (n : Nat) (signed : Bool) (v : Int) : Decidable (Rep n signed v) := by
  unfold Rep; split <;> infer_instance

/-- "Congruent modulo `2^N`" ([basic.fundamental]/2, [conv.integral]/3, [expr.shift]/2): the difference is a
multiple of `2^N`. -/
def Cong (n : Nat) (a b : Int) : Prop := ∃ k : Int, a - b = k * 2 ^ n

/-- [conv.integral]/3: the result of converting `x` to an integer type is the unique value of the destination type
that is congruent to `x` modulo `2^N`. -/
def Converts (n : Nat) (signed : Bool) (x r : Int) : Prop := Rep n signed r ∧ Cong n r x

/-- What the draft gives an operation: a value, or undefined behavior. -/
inductive Std where
  | value (v : Int)
  | undefined
  deriving DecidableEq, Repr

/-- [expr.pre]/4: if the result is not in the range of representable values for its type, the behavior is
undefined. This is the rule for the signed `+`, `-`, `*` and unary `-`. -/
def stdSigned (n : Nat) (r : Int) : Std :=
  if Rep n true r then .value r else .undefined

/-- [expr.mul]/4: `/` yields the algebraic quotient with any fractional part discarded. If the second operand is
zero the behavior is undefined; if the quotient is not representable in the type of the result, the behavior of
both `a/b` and `a%b` is undefined. -/
def stdDiv (n : Nat) (signed : Bool) (a b : Int) : Std :=
  if b = 0 then .undefined
  else if Rep n signed (Int.tdiv a b) then .value (Int.tdiv a b) else .undefined

/-- [expr.mul]/4: `%` yields the remainder of that division, under the same conditions. -/
def stdRem (n : Nat) (signed : Bool) (a b : Int) : Std :=
  if b = 0 then .undefined
  else if Rep n signed (Int.tdiv a b) then .value (Int.tmod a b) else .undefined

/-- [expr.shift]/1: the behavior is undefined if the right operand is negative, or greater than or equal to the
width of the promoted left operand. -/
def ShiftDefined (n : Nat) (b : Int) : Prop := 0 ≤ b ∧ b < (n : Int)

/-- The bit pattern of a value in a type of width `N`: its two's complement representation ([basic.fundamental]/3)
read as a natural number. -/
def pattern (n : Nat) (v : Int) : Nat := (v % 2 ^ n).toNat

/-- The agreement of an IR result with the draft: the same value, or a trap where the behavior is undefined. A
`stuck` result agrees with nothing. -/
def Agrees : Except Outcome Int → Std → Prop
  | .ok v, .value w => v = w
  | .error (.trap _), .undefined => True
  | _, _ => False

/-! ### Arithmetic facts -/

theorem two_pow_pos (n : Nat) : (0 : Int) < 2 ^ n := by
  exact_mod_cast Nat.two_pow_pos n

/-- `2^N` is twice `2^(N-1)`, for a positive width. -/
theorem two_pow_split {n : Nat} (hn : 0 < n) : (2 : Int) ^ n = 2 * 2 ^ (n - 1) := by
  obtain ⟨k, rfl⟩ : ∃ k, n = k + 1 := ⟨n - 1, by omega⟩
  simp [Int.pow_succ, Int.mul_comm]

theorem half_div {n : Nat} (hn : 0 < n) : (2 : Int) ^ n / 2 = 2 ^ (n - 1) := by
  rw [two_pow_split hn]
  omega

/-- A multiple of `m` strictly between `-m` and `m` is zero. -/
theorem mul_small {k m : Int} (hm : 0 < m) (h1 : -m < k * m) (h2 : k * m < m) : k = 0 := by
  rcases Int.lt_trichotomy k 0 with hk | hk | hk
  · have : k * m ≤ (-1) * m := Int.mul_le_mul_of_nonneg_right (by omega) (Int.le_of_lt hm)
    omega
  · exact hk
  · have : 1 * m ≤ k * m := Int.mul_le_mul_of_nonneg_right (by omega) (Int.le_of_lt hm)
    omega

theorem cong_emod {n : Nat} {a b : Int} (h : Cong n a b) : a % 2 ^ n = b % 2 ^ n := by
  obtain ⟨k, hk⟩ := h
  have : a = b + k * 2 ^ n := by omega
  rw [this, Int.add_mul_emod_self_right]

theorem emod_cong (n : Nat) (x : Int) : Cong n (x % 2 ^ n) x :=
  ⟨-(x / 2 ^ n), by rw [Int.emod_def, Int.neg_mul, Int.mul_comm]; omega⟩

/-- Two values of one type that are congruent modulo `2^N` are equal: the "unique" of [conv.integral]/3. -/
theorem rep_cong_unique {n : Nat} {s : Bool} (hn : 0 < n) {r₁ r₂ : Int}
    (h₁ : Rep n s r₁) (h₂ : Rep n s r₂) (h : Cong n r₁ r₂) : r₁ = r₂ := by
  obtain ⟨k, hk⟩ := h
  have hm := two_pow_pos n
  have hs := two_pow_split hn
  have hk0 : k = 0 := by
    apply mul_small hm
    · unfold Rep at h₁ h₂; split at h₁ <;> simp_all <;> omega
    · unfold Rep at h₁ h₂; split at h₁ <;> simp_all <;> omega
  subst hk0
  omega

/-! ### Conversion: `iconv`, and the reduction every wrapping operator ends with -/

/-- The IR's reduction is in the range of its type. -/
theorem wrapTo_rep {n : Nat} (hn : 0 < n) (s : Bool) (x : Int) : Rep n s (wrapTo n s x) := by
  have hm := two_pow_pos n
  have hs := two_pow_split hn
  have hh := half_div hn
  have h0 : 0 ≤ x % 2 ^ n := Int.emod_nonneg _ (by omega)
  have h1 : x % 2 ^ n < 2 ^ n := Int.emod_lt_of_pos _ hm
  unfold wrapTo Rep
  cases s <;> simp only [Bool.false_and, Bool.true_and, decide_eq_true_eq, hh] <;> simp
  · exact ⟨h0, h1⟩
  · split <;> omega

/-- The IR's reduction is congruent to its argument modulo `2^N`. -/
theorem wrapTo_cong (n : Nat) (s : Bool) (x : Int) : Cong n (wrapTo n s x) x := by
  obtain ⟨k, hk⟩ := emod_cong n x
  unfold wrapTo
  simp only
  split
  · exact ⟨k - 1, by rw [Int.sub_mul]; omega⟩
  · exact ⟨k, hk⟩

/-- [conv.integral]/3 for `iconv` (and for the same-width `bitcast`, which reads the pattern with the other
signedness): the IR's result is the converted value. -/
theorem iconv_converts {n : Nat} (hn : 0 < n) (s : Bool) (x : Int) : Converts n s x (wrapTo n s x) :=
  ⟨wrapTo_rep hn s x, wrapTo_cong n s x⟩

/-- And it is the only one: any value the draft allows for the conversion is the IR's. -/
theorem converts_unique {n : Nat} (hn : 0 < n) {s : Bool} {x r : Int} (h : Converts n s x r) :
    r = wrapTo n s x := by
  apply rep_cong_unique hn h.1 (wrapTo_rep hn s x)
  obtain ⟨k, hk⟩ := h.2
  obtain ⟨j, hj⟩ := wrapTo_cong n s x
  exact ⟨k - j, by rw [Int.sub_mul]; omega⟩

/-- A value of the type is left as it is ([conv.integral]/3: it is already the value congruent to itself). -/
theorem wrapTo_of_rep {n : Nat} (hn : 0 < n) {s : Bool} {x : Int} (h : Rep n s x) : wrapTo n s x = x :=
  (converts_unique hn ⟨h, ⟨0, by omega⟩⟩).symm

theorem inRange_iff (n : Nat) (s : Bool) (x : Int) : inRange n s x = true ↔ Rep n s x := by
  unfold inRange Rep minOf
  cases s <;> simp

/-! ### `+`, `-`, `*` -/

/-- The three operators as the mathematical operation on integers. -/
def arith : BinOp → Option (Int → Int → Int)
  | .wadd | .cadd => some (· + ·)
  | .wsub | .csub => some (· - ·)
  | .wmul | .cmul => some (· * ·)
  | _ => none

/-- [expr.pre]/4 for the checked operators `cadd`, `csub`, `cmul` on a signed type: the mathematical result when it
is representable, and a trap exactly when the behavior is undefined. The front end emits them for signed types
only (`ir_arith_name` in `be/nfcxx_ir.c`). -/
theorem checked_agrees {t : Ty} {n : Nat} (ht : infoOf t = some (n, true)) (a b : Int) :
    Agrees (evalBin .cadd t a b) (stdSigned n (a + b)) ∧
    Agrees (evalBin .csub t a b) (stdSigned n (a - b)) ∧
    Agrees (evalBin .cmul t a b) (stdSigned n (a * b)) := by
  refine ⟨?_, ?_, ?_⟩ <;>
  · simp only [evalBin, ht, stdSigned]
    split
    · next h => rw [ite_eq_left ((inRange_iff _ _ _).1 h)]; rfl
    · next h => rw [ite_eq_right (fun hr => h ((inRange_iff _ _ _).2 hr))]; trivial

/-- [basic.fundamental]/2 for the wrapping operators on an unsigned type: arithmetic is performed modulo `2^N`. -/
theorem wrapping_unsigned {t : Ty} {n : Nat} (ht : infoOf t = some (n, false)) (a b : Int) :
    evalBin .wadd t a b = .ok ((a + b) % 2 ^ n) ∧
    evalBin .wsub t a b = .ok ((a - b) % 2 ^ n) ∧
    evalBin .wmul t a b = .ok ((a * b) % 2 ^ n) := by
  simp [evalBin, ht, wrapTo_unsigned_eq]

/-- The wrapping operators on a signed type (`-fwrapv`, the default): where the draft gives a value ([expr.pre]/4),
the IR gives it. Where the draft leaves the behavior undefined, the IR gives the value congruent modulo `2^N`
(`wrapTo_cong`). -/
theorem wrapping_refines {t : Ty} {n : Nat} {s : Bool} (ht : infoOf t = some (n, s)) (hn : 0 < n) (a b : Int) :
    (Rep n s (a + b) → evalBin .wadd t a b = .ok (a + b)) ∧
    (Rep n s (a - b) → evalBin .wsub t a b = .ok (a - b)) ∧
    (Rep n s (a * b) → evalBin .wmul t a b = .ok (a * b)) := by
  refine ⟨?_, ?_, ?_⟩ <;>
  · intro h
    simp only [evalBin, ht]
    rw [wrapTo_of_rep hn h]

/-! ### `/` and `%` -/

/-- The IR's own truncating division is Lean's `Int.tdiv`. -/
theorem tdiv_eq (a b : Int) : Sem.tdiv a b = Int.tdiv a b := by
  have key : ∀ m k : Nat, Sem.tdiv (m : Int) (k : Int) = Int.tdiv m k := by
    intro m k
    have : (0 : Int) ≤ (m : Int) * (k : Int) := Int.mul_nonneg (Int.natCast_nonneg m) (Int.natCast_nonneg k)
    simp [Sem.tdiv, this]
  have hz : ∀ x : Int, Sem.tdiv 0 x = 0 := by intro x; simp [Sem.tdiv]
  have hz' : ∀ x : Int, Sem.tdiv x 0 = 0 := by intro x; simp [Sem.tdiv]
  -- a negative dividend or divisor with a nonzero partner changes the sign of the product
  have neg_l : ∀ m k : Nat, 0 < m → 0 < k → Sem.tdiv (-(m : Int)) (k : Int) = -Int.tdiv m k := by
    intro m k hm hk
    have hp : (0 : Int) < (m : Int) * (k : Int) := Int.mul_pos (by omega) (by omega)
    simp only [Sem.tdiv, Int.neg_mul, Int.natAbs_neg, Int.natAbs_natCast, ← Int.ofNat_tdiv]
    rw [ite_eq_right (by simp only [decide_eq_true_eq]; omega)]
  have neg_r : ∀ m k : Nat, 0 < m → 0 < k → Sem.tdiv (m : Int) (-(k : Int)) = -Int.tdiv m k := by
    intro m k hm hk
    have hp : (0 : Int) < (m : Int) * (k : Int) := Int.mul_pos (by omega) (by omega)
    simp only [Sem.tdiv, Int.mul_neg, Int.natAbs_neg, Int.natAbs_natCast, ← Int.ofNat_tdiv]
    rw [ite_eq_right (by simp only [decide_eq_true_eq]; omega)]
  have neg_b : ∀ m k : Nat, Sem.tdiv (-(m : Int)) (-(k : Int)) = Int.tdiv m k := by
    intro m k
    have : (0 : Int) ≤ (m : Int) * (k : Int) := Int.mul_nonneg (Int.natCast_nonneg m) (Int.natCast_nonneg k)
    simp only [Sem.tdiv, Int.neg_mul_neg, Int.natAbs_neg, Int.natAbs_natCast, ← Int.ofNat_tdiv]
    rw [ite_eq_left (by simpa using this)]
  rcases Int.natAbs_eq a with ha | ha <;> rcases Int.natAbs_eq b with hb | hb <;> rw [ha, hb]
  · exact key _ _
  · rcases Nat.eq_zero_or_pos a.natAbs with h | h
    · simp [h, hz]
    · rcases Nat.eq_zero_or_pos b.natAbs with h' | h'
      · simp [h', hz']
      · rw [neg_r _ _ h h', Int.tdiv_neg]
  · rcases Nat.eq_zero_or_pos a.natAbs with h | h
    · simp [h, hz]
    · rcases Nat.eq_zero_or_pos b.natAbs with h' | h'
      · simp [h', hz']
      · rw [neg_l _ _ h h', Int.neg_tdiv]
  · rw [neg_b, Int.neg_tdiv_neg]

/-- The quotient of two values of a type is representable, except for the smallest signed value divided by `-1`:
the one case [expr.mul]/4 leaves undefined besides division by zero. -/
theorem quot_rep_iff {n : Nat} (hn : 0 < n) {s : Bool} {a b : Int} (ha : Rep n s a) (hb : Rep n s b) (hb0 : b ≠ 0) :
    Rep n s (Int.tdiv a b) ↔ ¬ (s = true ∧ a = minOf n ∧ b = -1) := by
  have hm := two_pow_pos n
  have hh := two_pow_pos (n - 1)
  have hs := two_pow_split hn
  -- the size of the quotient
  have habs : (Int.tdiv a b).natAbs = a.natAbs / b.natAbs := Int.natAbs_tdiv a b
  have hle : (Int.tdiv a b).natAbs ≤ a.natAbs := by rw [habs]; exact Nat.div_le_self _ _
  have hbpos : 0 < b.natAbs := by omega
  cases s
  · -- unsigned: both operands are nonnegative, so the quotient is between 0 and a
    simp only [Rep, Bool.false_eq_true, ite_false] at ha hb ⊢
    simp only [false_and, not_false_eq_true, iff_true]
    have hq : Int.tdiv a b = a / b := Int.tdiv_eq_ediv_of_nonneg ha.1
    have hq0 : 0 ≤ a / b := Int.ediv_nonneg ha.1 hb.1
    rw [hq] at hle ⊢
    omega
  · simp only [Rep, ite_true] at ha hb ⊢
    simp only [true_and, minOf]
    constructor
    · rintro hq ⟨rfl, rfl⟩
      rw [Int.tdiv_neg, Int.tdiv_one] at hq
      omega
    · intro hne
      by_cases hb1 : b.natAbs = 1
      · -- the divisor is 1 or -1
        rcases Int.natAbs_eq b with h | h <;> rw [hb1] at h
        · rw [h]; simp only [Int.cast_ofNat_Int, Int.tdiv_one]; omega
        · rw [h]
          simp only [Int.cast_ofNat_Int, Int.tdiv_neg, Int.tdiv_one]
          have : a ≠ -(2 ^ (n - 1)) := fun h' => hne ⟨h', by omega⟩
          omega
      · -- a divisor of size at least 2 halves the size of the dividend
        have h2 : 2 ≤ b.natAbs := by omega
        have h3 := Nat.div_mul_le_self a.natAbs b.natAbs
        have h4 : a.natAbs / b.natAbs * 2 ≤ a.natAbs / b.natAbs * b.natAbs := Nat.mul_le_mul_left _ h2
        omega

/-- [expr.mul]/4 for `cdiv`: the truncated quotient when it is defined, and a trap exactly when the draft makes the
division undefined (a zero divisor, or a quotient that is not representable). -/
theorem cdiv_agrees {t : Ty} {n : Nat} {s : Bool} (ht : infoOf t = some (n, s)) (hn : 0 < n) {a b : Int}
    (ha : Rep n s a) (hb : Rep n s b) : Agrees (evalBin .cdiv t a b) (stdDiv n s a b) := by
  simp only [evalBin, ht, stdDiv]
  by_cases hb0 : b = 0
  · simp [hb0, Agrees]
  · have hq := quot_rep_iff hn ha hb hb0
    simp only [beq_iff_eq, hb0, ite_false, Bool.and_eq_true]
    by_cases hov : s = true ∧ a = minOf n ∧ b = -1
    · rw [ite_eq_left (by simpa [and_assoc] using hov), ite_eq_right (fun h => (hq.1 h) hov)]
      trivial
    · rw [ite_eq_right (by simpa [and_assoc] using hov), ite_eq_left (hq.2 hov), tdiv_eq, wrapTo_of_rep hn (hq.2 hov)]
      rfl

theorem natAbs_tmod (a b : Int) : (Int.tmod a b).natAbs = a.natAbs % b.natAbs := by
  cases a <;> cases b <;> simp only [Int.tmod, Int.natAbs_neg] <;> rfl

/-- The remainder of two values of a type is a value of the type. -/
theorem tmod_rep {n : Nat} {s : Bool} {a b : Int} (ha : Rep n s a) (hb : Rep n s b) (hb0 : b ≠ 0) :
    Rep n s (Int.tmod a b) := by
  have hlt : (Int.tmod a b).natAbs < b.natAbs := by
    rw [natAbs_tmod]
    exact Nat.mod_lt _ (by omega)
  cases s
  · simp only [Rep, Bool.false_eq_true, ite_false] at ha hb ⊢
    have := Int.tmod_nonneg b ha.1
    omega
  · simp only [Rep, ite_true] at ha hb ⊢
    omega

/-- [expr.mul]/4 for `crem`: the remainder of the truncated division, with `(a/b)*b + a%b = a`
(`Int.tdiv_add_tmod'`), under the same conditions as `cdiv`. -/
theorem crem_agrees {t : Ty} {n : Nat} {s : Bool} (ht : infoOf t = some (n, s)) (hn : 0 < n) {a b : Int}
    (ha : Rep n s a) (hb : Rep n s b) : Agrees (evalBin .crem t a b) (stdRem n s a b) := by
  simp only [evalBin, ht, stdRem]
  by_cases hb0 : b = 0
  · simp [hb0, Agrees]
  · have hq := quot_rep_iff hn ha hb hb0
    simp only [beq_iff_eq, hb0, ite_false, Bool.and_eq_true]
    by_cases hov : s = true ∧ a = minOf n ∧ b = -1
    · rw [ite_eq_left (by simpa [and_assoc] using hov), ite_eq_right (fun h => (hq.1 h) hov)]
      trivial
    · rw [ite_eq_right (by simpa [and_assoc] using hov), ite_eq_left (hq.2 hov), tdiv_eq, ← Int.tmod_def,
        wrapTo_of_rep hn (tmod_rep ha hb hb0)]
      rfl

/-! ### Shifts -/

/-- [expr.shift]/1: `cshl` and `cshr` trap exactly when the count is negative or not less than the width. -/
theorem shift_traps {t : Ty} {n : Nat} {s : Bool} (ht : infoOf t = some (n, s)) (a b : Int)
    (h : ¬ ShiftDefined n b) :
    Agrees (evalBin .cshl t a b) .undefined ∧ Agrees (evalBin .cshr t a b) .undefined := by
  have hc : (decide (b < 0) || decide (b ≥ (n : Int))) = true := by
    unfold ShiftDefined at h
    simp only [Bool.or_eq_true, decide_eq_true_eq]
    omega
  simp only [evalBin, ht, hc, ite_true]
  exact ⟨trivial, trivial⟩

/-- [expr.shift]/2: the value of `E1 << E2` is the unique value congruent to `E1 × 2^E2` modulo `2^N`. -/
theorem cshl_spec {t : Ty} {n : Nat} {s : Bool} (ht : infoOf t = some (n, s)) (hn : 0 < n) (a b : Int)
    (h : ShiftDefined n b) :
    ∃ r, evalBin .cshl t a b = .ok r ∧ Converts n s (a * 2 ^ b.toNat) r := by
  have hc : (decide (b < 0) || decide (b ≥ (n : Int))) = false := by
    unfold ShiftDefined at h
    simp only [Bool.or_eq_false_iff, decide_eq_false_iff_not]
    omega
  exact ⟨_, by simp only [evalBin, ht, hc]; rfl, iconv_converts hn s _⟩

/-- [expr.shift]/3: the value of `E1 >> E2` is `E1 / 2^E2`, rounded toward negative infinity. -/
theorem cshr_spec {t : Ty} {n : Nat} {s : Bool} (ht : infoOf t = some (n, s)) (hn : 0 < n) {a : Int} (b : Int)
    (ha : Rep n s a) (h : ShiftDefined n b) :
    evalBin .cshr t a b = .ok (Int.fdiv a (2 ^ b.toNat)) := by
  have hc : (decide (b < 0) || decide (b ≥ (n : Int))) = false := by
    unfold ShiftDefined at h
    simp only [Bool.or_eq_false_iff, decide_eq_false_iff_not]
    omega
  have hp := two_pow_pos b.toNat
  have hfd : Int.fdiv a (2 ^ b.toNat) = a / 2 ^ b.toNat := Int.fdiv_eq_ediv_of_nonneg a (Int.le_of_lt hp)
  -- the quotient lies between the dividend and zero (or -1), so it is a value of the type
  have hrep : Rep n s (a / 2 ^ b.toNat) := by
    have hm := two_pow_pos n
    have hh := two_pow_pos (n - 1)
    have hlo : a ≤ 0 → a ≤ a / 2 ^ b.toNat := by
      intro ha0
      apply Int.le_ediv_of_mul_le hp
      have : a * 2 ^ b.toNat ≤ a * 1 := Int.mul_le_mul_of_nonpos_left ha0 (by omega)
      omega
    have hhi : 0 ≤ a → a / 2 ^ b.toNat ≤ a := by
      intro ha0
      exact Int.ediv_le_self _ ha0
    have hneg : a < 0 → a / 2 ^ b.toNat < 0 := fun h' => Int.ediv_neg_of_neg_of_pos h' hp
    have hnn : 0 ≤ a → 0 ≤ a / 2 ^ b.toNat := fun h' => Int.ediv_nonneg h' (Int.le_of_lt hp)
    cases s
    · simp only [Rep, Bool.false_eq_true, ite_false] at ha ⊢
      have := hhi ha.1; have := hnn ha.1
      omega
    · simp only [Rep, ite_true] at ha ⊢
      by_cases h' : a < 0
      · have := hlo (by omega); have := hneg h'; omega
      · have := hhi (by omega); have := hnn (by omega); omega
  simp only [evalBin, ht, hc, Bool.false_eq_true, ite_false]
  rw [hfd, wrapTo_of_rep hn hrep]

/-! ### Unary `-` and `~` -/

/-- [expr.pre]/4 for `cneg` on a signed type: the negative when it is representable, a trap otherwise (the smallest
value). The front end emits `cneg` for signed types only. -/
theorem cneg_agrees {t : Ty} {n : Nat} (ht : infoOf t = some (n, true)) (hn : 0 < n) {a : Int}
    (ha : Rep n true a) : Agrees (evalUn .cneg t a) (stdSigned n (-a)) := by
  have hs := two_pow_split hn
  simp only [evalUn, ht, stdSigned, Bool.not_true, Bool.false_eq_true, ite_false, beq_iff_eq, minOf]
  simp only [Rep, ite_true] at ha ⊢
  by_cases h : a = -(2 ^ (n - 1))
  · rw [ite_eq_left h, ite_eq_right (by omega)]; trivial
  · rw [ite_eq_right h, ite_eq_left (by omega)]; rfl

/-- [expr.unary.op]/8: the negative of an unsigned quantity is computed by subtracting its value from `2^N`. -/
theorem wneg_unsigned {t : Ty} {n : Nat} (ht : infoOf t = some (n, false)) (a : Int) :
    evalUn .wneg t a = .ok ((2 ^ n - a) % 2 ^ n) := by
  simp only [evalUn, ht, wrapTo_unsigned_eq]
  congr 1
  apply cong_emod
  exact ⟨-1, by omega⟩

/-- Signed `wneg`: the draft's value where it has one. -/
theorem wneg_refines {t : Ty} {n : Nat} {s : Bool} (ht : infoOf t = some (n, s)) (hn : 0 < n) {a : Int}
    (h : Rep n s (-a)) : evalUn .wneg t a = .ok (-a) := by
  simp only [evalUn, ht]
  rw [wrapTo_of_rep hn h]

/-- [expr.unary.op]/10: `~` gives the ones' complement of its operand. A value and its complement add up to the
pattern of all ones: `2^N - 1` in an unsigned type, `-1` in a signed one. -/
theorem bnot_spec {t : Ty} {n : Nat} {s : Bool} (ht : infoOf t = some (n, s)) (hn : 0 < n) {a : Int}
    (ha : Rep n s a) :
    ∃ r, evalUn .bnot t a = .ok r ∧ Rep n s r ∧ a + r = if s then -1 else 2 ^ n - 1 := by
  refine ⟨_, by simp only [evalUn, ht]; rfl, wrapTo_rep hn s _, ?_⟩
  cases s
  · simp only [Rep, Bool.false_eq_true, ite_false] at ha ⊢
    have : wrapTo n false (-a - 1) = 2 ^ n - 1 - a := by
      symm
      apply converts_unique hn
      exact ⟨by simp only [Rep, Bool.false_eq_true, ite_false]; omega, ⟨1, by omega⟩⟩
    omega
  · simp only [Rep, ite_true] at ha ⊢
    have : wrapTo n true (-a - 1) = -a - 1 :=
      wrapTo_of_rep hn (by simp only [Rep, ite_true]; omega)
    omega

/-! ### `&`, `|`, `^` -/

/-- The pattern of a reduced value is the pattern of the value. -/
theorem pattern_wrapTo (n : Nat) (s : Bool) (x : Int) : pattern n (wrapTo n s x) = pattern n x := by
  unfold pattern
  rw [cong_emod (wrapTo_cong n s x)]

theorem pattern_lt (n : Nat) (x : Int) : pattern n x < 2 ^ n := by
  have hm := two_pow_pos n
  have h0 : 0 ≤ x % 2 ^ n := Int.emod_nonneg _ (by omega)
  have h1 : x % 2 ^ n < 2 ^ n := Int.emod_lt_of_pos _ hm
  unfold pattern
  have : ((2 ^ n : Nat) : Int) = 2 ^ n := by norm_cast
  omega

theorem pattern_ofNat {n k : Nat} (h : k < 2 ^ n) : pattern n (Int.ofNat k) = k := by
  unfold pattern
  have : ((2 ^ n : Nat) : Int) = 2 ^ n := by norm_cast
  show ((k : Int) % 2 ^ n).toNat = k
  rw [Int.emod_eq_of_lt (Int.natCast_nonneg k) (by rw [← this]; exact Int.ofNat_lt.2 h)]
  rfl

/-- [expr.bit.and]/1, [expr.xor]/1, [expr.or]/1 with [basic.fundamental]/3-4: each bit of the result is the AND
(exclusive OR, inclusive OR) of the corresponding bits of the operands' two's complement patterns. -/
theorem bitwise_spec {t : Ty} {n : Nat} {s : Bool} (ht : infoOf t = some (n, s)) (hn : 0 < n) (a b : Int) :
    (∃ r, evalBin .band t a b = .ok r ∧ Rep n s r ∧
      ∀ i, (pattern n r).testBit i = ((pattern n a).testBit i && (pattern n b).testBit i)) ∧
    (∃ r, evalBin .bor t a b = .ok r ∧ Rep n s r ∧
      ∀ i, (pattern n r).testBit i = ((pattern n a).testBit i || (pattern n b).testBit i)) ∧
    (∃ r, evalBin .bxor t a b = .ok r ∧ Rep n s r ∧
      ∀ i, (pattern n r).testBit i = ((pattern n a).testBit i ^^ (pattern n b).testBit i)) := by
  have hu : ∀ x, (wrapTo n false x).toNat = pattern n x := fun x => by rw [wrapTo_unsigned_eq]; rfl
  refine ⟨⟨_, by simp only [evalBin, ht]; rfl, wrapTo_rep hn s _, fun i => ?_⟩,
          ⟨_, by simp only [evalBin, ht]; rfl, wrapTo_rep hn s _, fun i => ?_⟩,
          ⟨_, by simp only [evalBin, ht]; rfl, wrapTo_rep hn s _, fun i => ?_⟩⟩
  · simp only [hu, pattern_wrapTo, ite_true, Bool.false_eq_true, ite_false]
    rw [pattern_ofNat (Nat.and_lt_two_pow _ (pattern_lt n b)), Nat.testBit_and]
  · simp only [hu, pattern_wrapTo, ite_true, Bool.false_eq_true, ite_false]
    rw [pattern_ofNat (Nat.or_lt_two_pow (pattern_lt n a) (pattern_lt n b)), Nat.testBit_or]
  · simp only [hu, pattern_wrapTo, Bool.false_eq_true, ite_false]
    rw [pattern_ofNat (Nat.xor_lt_two_pow (pattern_lt n a) (pattern_lt n b)), Nat.testBit_xor]

/-! ### Comparisons -/

/-- [expr.rel]/5, [expr.eq]/7: the operators compare the values of their (converted) operands and yield `true` or
`false`. The signed and unsigned forms are the same test in the IR, because its values are the mathematical
integers. -/
theorem cmp_spec (a b : Int) :
    evalCmp .eq a b = .ok (if a = b then 1 else 0) ∧
    evalCmp .ne a b = .ok (if a ≠ b then 1 else 0) ∧
    evalCmp .lts a b = .ok (if a < b then 1 else 0) ∧
    evalCmp .ltu a b = .ok (if a < b then 1 else 0) ∧
    evalCmp .les a b = .ok (if a ≤ b then 1 else 0) ∧
    evalCmp .leu a b = .ok (if a ≤ b then 1 else 0) := by
  simp [evalCmp]

/-! ### The types

The widths that `intInfo?` gives are positive, so the `0 < n` of the theorems above holds for every integer type
of the IR. They are the LP64 widths, within [basic.fundamental]/1-5 and Table [basic.fundamental.width]. -/

theorem intInfo_pos {name : String} {n : Nat} {s : Bool} (h : intInfo? name = some (n, s)) : 0 < n := by
  unfold intInfo? at h
  split at h <;> simp at h <;> omega

theorem infoOf_pos {t : Ty} {n : Nat} {s : Bool} (h : infoOf t = some (n, s)) : 0 < n := by
  unfold infoOf at h
  cases hp : primName t with
  | none => simp [hp] at h
  | some name => simp [hp] at h; exact intInfo_pos h

/-! ### Results stay in their type

Every integer operator, given values of its type, gives a value of its type (or traps, or is stuck): the `Rep`
hypotheses of the theorems above hold again for the result. The checked forms `cadd`, `csub`, `cmul` and `cneg`
are forms for signed types (`docs/notes/pathb-stage2.md`, section 4): on an unsigned type the first three trap where
the draft reduces modulo `2^N`, and `cneg` is stuck. -/

theorem evalBin_rep {op : BinOp} {t : Ty} {n : Nat} {s : Bool} (ht : infoOf t = some (n, s)) {a b r : Int}
    (h : evalBin op t a b = .ok r) : Rep n s r := by
  have hn := infoOf_pos ht
  have hw : ∀ x, Rep n s (wrapTo n s x) := wrapTo_rep hn s
  have hck : ∀ x : Int, (if inRange n s x = true then (Except.ok x : Except Outcome Int)
      else .error (.trap "signed overflow")) = .ok r → Rep n s r := by
    intro x hx
    split at hx
    · next hin => cases hx; exact (inRange_iff _ _ _).1 hin
    · cases hx
  cases op <;> simp only [evalBin, ht] at h
  case wadd => cases h; exact hw _
  case wsub => cases h; exact hw _
  case wmul => cases h; exact hw _
  case cadd => exact hck _ h
  case csub => exact hck _ h
  case cmul => exact hck _ h
  case cdiv => (repeat' split at h) <;> first | (cases h; exact hw _) | cases h
  case crem => (repeat' split at h) <;> first | (cases h; exact hw _) | cases h
  case cshl => (repeat' split at h) <;> first | (cases h; exact hw _) | cases h
  case cshr => (repeat' split at h) <;> first | (cases h; exact hw _) | cases h
  case band => cases h; exact hw _
  case bor => cases h; exact hw _
  case bxor => cases h; exact hw _
  all_goals cases h

theorem evalUn_rep {op : UnOp} {t : Ty} {n : Nat} {s : Bool} (ht : infoOf t = some (n, s)) {a r : Int}
    (ha : Rep n s a) (h : evalUn op t a = .ok r) : Rep n s r := by
  have hn := infoOf_pos ht
  have hs := two_pow_split hn
  cases op <;> simp only [evalUn, ht] at h
  case wneg => cases h; exact wrapTo_rep hn s _
  case bnot => cases h; exact wrapTo_rep hn s _
  case cneg =>
    cases s
    · simp at h
    · simp only [Bool.not_true, Bool.false_eq_true, ite_false, beq_iff_eq, minOf] at h
      split at h
      · cases h
      · cases h
        simp only [Rep, ite_true] at ha ⊢
        omega
  case fneg => cases h

/-! ### Checks by evaluation: the draft's own examples and corner cases -/

example : stdDiv 32 true (-7) 2 = .value (-3) := by decide
example : stdRem 32 true (-7) 2 = .value (-1) := by decide
example : (match stdDiv 32 true (-2147483648) (-1) with | .undefined => true | _ => false) = true := by decide
example : wrapTo 32 false (-1) = 4294967295 := by decide
example : Int.fdiv (-1) (2 ^ 3) = -1 := by decide

end Nfcxx.IR.CxxInt
