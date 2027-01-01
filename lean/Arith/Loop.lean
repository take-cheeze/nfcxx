/-!
How often an ONNX `Loop` runs, when its condition is constant, forwarded unchanged, or compares 64-bit integers that
change by a constant amount per pass.

`Runs` is what the operator does, with int64 arithmetic that wraps around. `trips` is the function onnxsim runs, and
`trips_correct` says that an answer of it is the number of passes, whatever the values it knows nothing about are.
-/

namespace Nfcxx.Arith

/-- An int64 in the body of a loop: `iter` is the number of the pass, from 0; `carried j` is the value of the `j`-th
carried value before the pass; `unknown` is anything else. -/
inductive Val where
  | num (n : Int)
  | iter
  | carried (j : Nat)
  | add (a b : Val)
  | sub (a b : Val)
  | unknown (k : Nat)

/-- A condition: `same` is the one that let the pass run. -/
inductive Cond where
  | num (b : Bool)
  | same
  | less (a b : Val)
  | lessEq (a b : Val)
  | unknown (k : Nat)

structure Loop where
  /-- The trip count; `none` when it is left out. -/
  limit : Option Int
  /-- The condition before the first pass. -/
  start : Cond
  /-- The condition after a pass, in terms of the values before it. -/
  next : Cond
  /-- For each carried value, the first one and the one after a pass. -/
  carried : List (Val × Val)

/-! ### What a loop does -/

def wrap64 (x : Int) : Int := (x + 9223372036854775808) % 18446744073709551616 - 9223372036854775808

def Val.eval (i : Int) (c u : Nat → Int) : Val → Int
  | num n => wrap64 n
  | iter => i
  | carried j => c j
  | add a b => wrap64 (a.eval i c u + b.eval i c u)
  | sub a b => wrap64 (a.eval i c u - b.eval i c u)
  | unknown k => u k

def Cond.eval (i : Int) (c u : Nat → Int) (before : Bool) : Cond → Bool
  | num b => b
  | same => before
  | less a b => decide (a.eval i c u < b.eval i c u)
  | lessEq a b => decide (a.eval i c u ≤ b.eval i c u)
  | unknown k => decide (u k ≠ 0)

/-- The carried values before pass `p`. `u 0` gives the unknown values outside the loop, `u (p + 1)` those of pass
`p`. -/
def carriedAt (cs : List (Val × Val)) (u : Nat → Nat → Int) : Nat → Nat → Int
  | 0, j => match cs[j]? with
    | some (a, _) => a.eval 0 (u 0) (u 0)
    | none => u 0 j
  | p + 1, j => match cs[j]? with
    | some (_, b) => b.eval (wrap64 p) (carriedAt cs u p) (u (p + 1))
    | none => u (p + 1) j

/-- The condition before pass `p`. -/
def condAt (L : Loop) (u : Nat → Nat → Int) : Nat → Bool
  | 0 => L.start.eval 0 (u 0) (u 0) true
  | p + 1 => L.next.eval (wrap64 p) (carriedAt L.carried u p) (u (p + 1)) (condAt L u p)

/-- Pass `p` runs if all before it did, the trip count allows it, and the condition holds. -/
def Goes (L : Loop) (u : Nat → Nat → Int) (p : Nat) : Prop := (∀ m, L.limit = some m → (p : Int) < m) ∧ condAt L u p = true

/-- The loop runs exactly `n` times. -/
def Runs (L : Loop) (u : Nat → Nat → Int) (n : Nat) : Prop := (∀ p, p < n → Goes L u p) ∧ ¬ Goes L u n

theorem runs_unique {L : Loop} {u : Nat → Nat → Int} {m n : Nat} (hm : Runs L u m) (hn : Runs L u n) : m = n := by
  rcases Nat.lt_trichotomy m n with h | h | h
  · exact absurd (hn.1 m h) hm.2
  · exact h
  · exact absurd (hm.1 n h) hn.2

/-! ### The function -/

def maxCoefficient : Int := 1099511627776
def maxCounted : Int := 1048576

/-- `start + pass * step`, if both are small enough. -/
def bounded (s t : Int) : Option (Int × Int) :=
  if -maxCoefficient ≤ s ∧ s ≤ maxCoefficient ∧ -maxCoefficient ≤ t ∧ t ≤ maxCoefficient then some (s, t) else none

/-- By how much `v`, the next value of the `j`-th carried value, exceeds that value. -/
def stepOf (j : Nat) : Val → Option Int
  | .carried k => if k = j then some 0 else none
  | .add (.carried k) (.num c) => if k = j then some c else none
  | .add (.num c) (.carried k) => if k = j then some c else none
  | .sub (.carried k) (.num c) =>
    if k = j ∧ -maxCoefficient ≤ c ∧ c ≤ maxCoefficient then some (-c) else none
  | _ => none

def linear (cs : List (Val × Val)) : Val → Option (Int × Int)
  | .num n => bounded n 0
  | .iter => some (0, 1)
  | .carried j => match cs[j]? with
    | some (.num s, b) => match stepOf j b with
      | some t => bounded s t
      | none => none
    | _ => none
  | .add a b => match linear cs a, linear cs b with
    | some (s, t), some (s', t') => bounded (s + s') (t + t')
    | _, _ => none
  | .sub a b => match linear cs a, linear cs b with
    | some (s, t), some (s', t') => bounded (s - s') (t - t')
    | _, _ => none
  | .unknown _ => none

/-- At most the trip count, which is at least 0. -/
def cap (limit : Option Int) (n : Int) : Int := match limit with
  | some m => if m ≤ 0 then 0 else if m ≤ n then m else n
  | none => n

/-- Only the trip count ends the loop. -/
def untilLimit : Option Int → Option Int
  | some m => some (if m ≤ 0 then 0 else m)
  | none => none

def fewPasses : Option Int → Bool
  | some m => decide (m ≤ maxCounted)
  | none => false

/-- The loop goes on after pass `p` while `s + p * t < 0`; `still` when neither side of the comparison changes. -/
def whileNegative (limit : Option Int) (s t : Int) (still : Bool) : Option Int :=
  if 0 ≤ s then some (cap limit 1)
  else if t ≤ 0 then
    if fewPasses limit || still then untilLimit limit else none
  else
    let n := (-s + t - 1) / t + 1
    if n ≤ maxCounted ∨ fewPasses limit = true then some (cap limit n) else none

/-- The first condition, if it can be told. -/
def startsWith : Cond → Option Bool
  | .num b => some b
  | .less a b => match linear [] a, linear [] b with
    | some (s, _), some (s', _) => some (decide (s < s'))
    | _, _ => none
  | .lessEq a b => match linear [] a, linear [] b with
    | some (s, _), some (s', _) => some (decide (s ≤ s'))
    | _, _ => none
  | _ => none

def whileCond (L : Loop) : Option Int := match L.next with
  | .num true => untilLimit L.limit
  | .same => untilLimit L.limit
  | .num false => some (cap L.limit 1)
  | .less a b => match linear L.carried a, linear L.carried b with
    | some (s, t), some (s', t') => whileNegative L.limit (s - s') (t - t') (decide (t = 0) && decide (t' = 0))
    | _, _ => none
  | .lessEq a b => match linear L.carried a, linear L.carried b with
    | some (s, t), some (s', t') => whileNegative L.limit (s - s' - 1) (t - t') (decide (t = 0) && decide (t' = 0))
    | _, _ => none
  | .unknown _ => none

/-- How often the loop runs, or `none` when that is not known (or never ends). -/
def trips (L : Loop) : Option Int := match startsWith L.start with
  | none => none
  | some false => some 0
  | some true => whileCond L

/-! ### The values of a pass -/

theorem wrap64_small {x : Int} (h : -9223372036854775808 ≤ x) (h' : x ≤ 9223372036854775807) : wrap64 x = x := by
  unfold wrap64; omega

theorem wrap64_add (x y : Int) : wrap64 (wrap64 x + wrap64 y) = wrap64 (x + y) := by unfold wrap64; omega
theorem wrap64_sub (x y : Int) : wrap64 (wrap64 x - wrap64 y) = wrap64 (x - y) := by unfold wrap64; omega
theorem wrap64_wrap (x : Int) : wrap64 (wrap64 x) = wrap64 x := by unfold wrap64; omega

theorem bounded_eq {s t : Int} {r : Int × Int} (h : bounded s t = some r) :
    r = (s, t) ∧ -maxCoefficient ≤ s ∧ s ≤ maxCoefficient ∧ -maxCoefficient ≤ t ∧ t ≤ maxCoefficient := by
  unfold bounded at h
  split at h
  · next hb => exact ⟨(Option.some.inj h).symm, hb⟩
  · cases h

theorem stepOf_eval {j : Nat} {v : Val} {t : Int} (h : stepOf j v = some t) (i : Int) (c u : Nat → Int) (x : Int)
    (hc : c j = wrap64 x) : v.eval i c u = wrap64 (x + t) := by
  unfold stepOf at h
  split at h
  · next k => split at h
              · next hk => cases h; subst hk; simp [Val.eval, hc]
              · cases h
  · next k n => split at h
                · next hk => cases h; subst hk; simp only [Val.eval, hc, wrap64_add]
                · cases h
  · next n k => split at h
                · next hk => cases h; subst hk; simp only [Val.eval, hc, wrap64_add, Int.add_comm]
                · cases h
  · next k n => split at h
                · next hk => cases h; obtain ⟨hk, _⟩ := hk; subst hk
                             simp only [Val.eval, hc, wrap64_sub]; rw [Int.sub_eq_add_neg]
                · cases h
  · cases h

theorem carriedAt_linear {cs : List (Val × Val)} {j : Nat} {s t : Int} {b : Val} (hj : cs[j]? = some (.num s, b))
    (hb : stepOf j b = some t) (u : Nat → Nat → Int) : ∀ p : Nat, carriedAt cs u p j = wrap64 (s + p * t)
  | 0 => by simp [carriedAt, hj, Val.eval]
  | p + 1 => by
    have ih := carriedAt_linear hj hb u p
    simp only [carriedAt, hj]
    rw [stepOf_eval hb _ _ _ _ ih]
    congr 1
    rw [Int.natCast_succ, Int.add_mul, Int.one_mul, Int.add_assoc]

/-- A value found linear is `s + p * t` on pass `p`, wrapped around. -/
theorem linear_eval {cs : List (Val × Val)} (c u : Nat → Int) (p : Nat)
    (hc : ∀ j s t b, cs[j]? = some (.num s, b) → stepOf j b = some t → c j = wrap64 (s + p * t)) :
    ∀ (v : Val) {s t : Int}, linear cs v = some (s, t) → v.eval (wrap64 p) c u = wrap64 (s + p * t)
  | .num n, s, t, h => by
    have := (bounded_eq h).1; cases this; simp [Val.eval]
  | .iter, s, t, h => by simp only [linear, Option.some.injEq, Prod.mk.injEq] at h; simp [Val.eval, ← h.1, ← h.2]
  | .carried j, s, t, h => by
    unfold linear at h
    split at h
    · next s' b hj =>
      split at h
      · next t' hb => have := (bounded_eq h).1; cases this; exact hc j _ _ b hj hb
      · cases h
    · cases h
  | .add a b, s, t, h => by
    unfold linear at h
    split at h
    · next s1 t1 s2 t2 ha hb =>
      have := (bounded_eq h).1; cases this
      simp only [Val.eval, linear_eval c u p hc a ha, linear_eval c u p hc b hb, wrap64_add]
      congr 1; rw [Int.mul_add]; omega
    · cases h
  | .sub a b, s, t, h => by
    unfold linear at h
    split at h
    · next s1 t1 s2 t2 ha hb =>
      have := (bounded_eq h).1; cases this
      simp only [Val.eval, linear_eval c u p hc a ha, linear_eval c u p hc b hb, wrap64_sub]
      congr 1; rw [Int.mul_sub]; omega
    · cases h
  | .unknown _, _, _, h => by cases h

theorem linear_bounds {cs : List (Val × Val)} : ∀ (v : Val) {s t : Int}, linear cs v = some (s, t) →
    -maxCoefficient ≤ s ∧ s ≤ maxCoefficient ∧ -maxCoefficient ≤ t ∧ t ≤ maxCoefficient := by
  intro v s t h
  unfold linear at h
  split at h
  · have := bounded_eq h; cases this.1; exact this.2
  · cases h; decide
  · split at h
    · split at h
      · have := bounded_eq h; cases this.1; exact this.2
      · cases h
    · cases h
  · split at h
    · have := bounded_eq h; cases this.1; exact this.2
    · cases h
  · split at h
    · have := bounded_eq h; cases this.1; exact this.2
    · cases h
  · cases h

/-- Within `maxCounted` passes a linear value does not reach the ends of an int64; one that stands still never does. -/
theorem linear_exact {cs : List (Val × Val)} {v : Val} {s t : Int} (h : linear cs v = some (s, t)) (p : Nat)
    (hp : (p : Int) ≤ maxCounted ∨ t = 0) : wrap64 (s + p * t) = s + p * t := by
  have hb := linear_bounds v h
  unfold maxCoefficient at hb
  unfold maxCounted at hp
  rcases hp with hp | hp
  · have h1 := Int.mul_le_mul_of_nonneg_left hb.2.2.2 (Int.natCast_nonneg p)
    have h2 := Int.mul_le_mul_of_nonneg_left hb.2.2.1 (Int.natCast_nonneg p)
    apply wrap64_small <;> omega
  · subst hp; rw [Int.mul_zero]; apply wrap64_small <;> omega

/-! ### The number of passes -/

theorem runs_untilLimit {L : Loop} {u : Nat → Nat → Int} {n : Int} (h : untilLimit L.limit = some n)
    (hc : ∀ p : Nat, (∀ m, L.limit = some m → (p : Int) < m) → condAt L u p = true) : 0 ≤ n ∧ Runs L u n.toNat := by
  unfold untilLimit at h
  split at h
  · next m hm =>
    cases h
    refine ⟨by split <;> omega, fun p hp => ?_, fun hg => ?_⟩
    · have hl : ∀ m', L.limit = some m' → (p : Int) < m' := by
        intro m' hm'; rw [hm] at hm'; cases hm'; split at hp <;> omega
      exact ⟨hl, hc p hl⟩
    · have := hg.1 m hm; split at this <;> omega
  · cases h

/-- The condition holds before the first `n` passes and not after them. -/
theorem runs_cap {L : Loop} {u : Nat → Nat → Int} {n : Int} (hn : 1 ≤ n)
    (hc : ∀ p : Nat, (p : Int) < cap L.limit n → condAt L u p = true)
    (he : cap L.limit n = n → condAt L u n.toNat = false) : 0 ≤ cap L.limit n ∧ Runs L u (cap L.limit n).toNat := by
  have h0 : 0 ≤ cap L.limit n := by unfold cap; split <;> (try split) <;> (try split) <;> omega
  refine ⟨h0, fun p hp => ⟨fun m hm => ?_, hc p (by omega)⟩, fun hg => ?_⟩
  · unfold cap at hp; rw [hm] at hp; simp only at hp; split at hp <;> (try split at hp) <;> omega
  · by_cases hcap : cap L.limit n = n
    · have h1 := hg.2; rw [hcap, he hcap] at h1; cases h1
    · cases hl : L.limit with
      | none => rw [hl] at hcap; exact hcap rfl
      | some m =>
        have h1 := hg.1 m hl
        rw [hl] at h1 hcap; unfold cap at h1 hcap; simp only at h1 hcap
        split at h1 <;> (try split at h1) <;> simp_all <;> omega

theorem cap_le {limit : Option Int} {n : Int} (hn : 1 ≤ n) (h : n ≤ maxCounted ∨ fewPasses limit = true) :
    cap limit n ≤ maxCounted := by
  unfold fewPasses at h; unfold cap maxCounted at *
  cases limit with
  | none => simp at h ⊢; exact h
  | some m => simp only [decide_eq_true_eq] at h ⊢; split <;> (try split) <;> omega

theorem runs_whileNegative {L : Loop} {u : Nat → Nat → Int} {s t : Int} {still : Bool} {n : Int}
    (h : whileNegative L.limit s t still = some n) (h0 : condAt L u 0 = true)
    (hc : ∀ p : Nat, (p : Int) ≤ maxCounted ∨ still = true → condAt L u (p + 1) = decide (s + p * t < 0)) :
    0 ≤ n ∧ Runs L u n.toNat := by
  unfold whileNegative at h
  split at h
  · next hs =>
    cases h
    refine runs_cap (by omega) (fun p hp => ?_) (fun _ => ?_)
    · have : cap L.limit 1 ≤ 1 := by unfold cap; split <;> (try split) <;> (try split) <;> omega
      have : p = 0 := by omega
      subst this; exact h0
    · have := hc 0 (Or.inl (by decide)); simp at this ⊢; rw [this]; simp; omega
  · next hs =>
    split at h
    · next ht =>
      split at h
      · next hf =>
        refine runs_untilLimit h (fun p hp => ?_)
        cases p with
        | zero => exact h0
        | succ p =>
          have hb : (p : Int) ≤ maxCounted ∨ still = true := by
            rcases Bool.or_eq_true _ _ ▸ hf with hf | hf
            · unfold fewPasses at hf; split at hf
              · next m hm => have := hp m hm; simp only [decide_eq_true_eq] at hf; left; omega
              · cases hf
            · exact Or.inr hf
          rw [hc p hb, decide_eq_true_eq]
          have := Int.mul_le_mul_of_nonneg_left ht (Int.natCast_nonneg p)
          simp only [Int.mul_zero] at this; omega
      · cases h
    · next ht =>
      simp only at h
      split at h
      · next hsmall =>
        cases h
        have ht' : 0 < t := by omega
        have hd := Int.mul_ediv_add_emod (-s + t - 1) t
        have hm1 := Int.emod_nonneg (-s + t - 1) (show t ≠ 0 by omega)
        have hm2 := Int.emod_lt_of_pos (-s + t - 1) ht'
        have hk0 : 0 ≤ (-s + t - 1) / t := Int.ediv_nonneg (by omega) (by omega)
        generalize (-s + t - 1) / t = k at *
        rw [Int.mul_comm] at hd
        have hcap := cap_le (show 1 ≤ k + 1 by omega) hsmall
        refine runs_cap (by omega) (fun p hp => ?_) (fun he => ?_)
        · cases p with
          | zero => exact h0
          | succ p =>
            have hle : cap L.limit (k + 1) ≤ k + 1 := by
              unfold cap; split <;> (try split) <;> (try split) <;> omega
            rw [hc p (Or.inl (by omega)), decide_eq_true_eq]
            have h1 : ((p : Int) + 1) * t ≤ k * t := Int.mul_le_mul_of_nonneg_right (by omega) (by omega)
            rw [Int.add_mul, Int.one_mul] at h1
            omega
        · have hk : (k + 1).toNat = k.toNat + 1 := by omega
          rw [hk, hc k.toNat (Or.inl (by omega)), decide_eq_false_iff_not, Int.toNat_of_nonneg hk0]
          omega
      · cases h

theorem startsWith_eval {L : Loop} {b : Bool} (h : startsWith L.start = some b) (u : Nat → Nat → Int) :
    condAt L u 0 = b := by
  have key : ∀ (v : Val) {s t : Int}, linear [] v = some (s, t) → v.eval 0 (u 0) (u 0) = s := by
    intro v s t hv
    have h1 := linear_eval (cs := []) (u 0) (u 0) 0 (by intro j s t b hj; simp at hj) v hv
    have h2 := linear_exact hv 0 (Or.inl (by decide))
    rw [h2] at h1
    simpa [show wrap64 0 = 0 from rfl] using h1
  show L.start.eval 0 (u 0) (u 0) true = b
  generalize L.start = c at h
  cases c with
  | num _ => simpa [startsWith, Cond.eval] using h
  | same => cases h
  | unknown _ => cases h
  | less a a' =>
    simp only [startsWith] at h
    split at h
    · next ha hb => cases h; simp only [Cond.eval, key _ ha, key _ hb]
    · cases h
  | lessEq a a' =>
    simp only [startsWith] at h
    split at h
    · next ha hb => cases h; simp only [Cond.eval, key _ ha, key _ hb]
    · cases h

/-- **An answer is the number of passes.** -/
theorem trips_correct {L : Loop} {n : Int} (h : trips L = some n) (u : Nat → Nat → Int) : 0 ≤ n ∧ Runs L u n.toNat := by
  have val : ∀ (v : Val) {s t : Int} (p : Nat), linear L.carried v = some (s, t) →
      (p : Int) ≤ maxCounted ∨ t = 0 → v.eval (wrap64 p) (carriedAt L.carried u p) (u (p + 1)) = s + p * t := by
    intro v s t p hv hp
    rw [linear_eval _ _ p (fun j s t b hj hb => carriedAt_linear hj hb u p) v hv, linear_exact hv p hp]
  unfold trips at h
  split at h
  · cases h
  · next hs =>
    cases h
    refine ⟨by omega, fun p hp => absurd hp (by simp), fun hg => ?_⟩
    have := hg.2; rw [show (0 : Int).toNat = 0 from rfl, startsWith_eval hs u] at this; cases this
  · next hs =>
    have h0 := startsWith_eval hs u
    unfold whileCond at h
    split at h
    · next hn =>
      refine runs_untilLimit h (fun p _ => ?_)
      cases p with
      | zero => exact h0
      | succ p => simp only [condAt, hn, Cond.eval]
    · next hn =>
      have all : ∀ p, condAt L u p = true := by
        intro p
        induction p with
        | zero => exact h0
        | succ p ih => simp only [condAt, hn, Cond.eval]; exact ih
      exact runs_untilLimit h (fun p _ => all p)
    · next hn =>
      cases h
      refine runs_cap (by omega) (fun p hp => ?_) (fun _ => ?_)
      · have : cap L.limit 1 ≤ 1 := by unfold cap; split <;> (try split) <;> (try split) <;> omega
        have : p = 0 := by omega
        subst this; exact h0
      · show condAt L u 1 = false; simp only [condAt, hn, Cond.eval]
    · next hn =>
      split at h
      · next s t s' t' ha hb =>
        refine runs_whileNegative h h0 (fun p hp => ?_)
        · simp only [Bool.and_eq_true, decide_eq_true_eq] at hp
          simp only [condAt, hn, Cond.eval, val _ p ha (hp.imp id And.left), val _ p hb (hp.imp id And.right),
            Int.mul_sub]
          congr 1; apply propext; omega
      · cases h
    · next hn =>
      split at h
      · next s t s' t' ha hb =>
        refine runs_whileNegative h h0 (fun p hp => ?_)
        · simp only [Bool.and_eq_true, decide_eq_true_eq] at hp
          simp only [condAt, hn, Cond.eval, val _ p ha (hp.imp id And.left), val _ p hb (hp.imp id And.right),
            Int.mul_sub]
          congr 1; apply propext; omega
      · cases h
    · cases h

end Nfcxx.Arith
