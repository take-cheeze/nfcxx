/-!
The rescaling of an integer accumulator to its output type. A runtime computes

    clamp (rint (fl (fl acc * m32)) + zy)

with `fl` the rounding to a 32-bit float and `m32` a float near the exact multiplier `m = sa * sb / sy`; what is meant is
`clamp (rint (acc * m) + zy)`. `compare` finds every accumulator of a range where the two differ, and whether they ever
differ by more than one.

- `rnd` is the rounding of `n / d` to an integer, half to even: `rnd_spec` says so and `rnd_unique` that nothing else is;
- `fl` rounds an integer to 24 significant bits. `fl_float`, `fl_nearest`, `fl_even`: the result has 24 bits, no number
  of 24 bits is nearer, and between two equally near ones it is the even one. `fl_error`: it is off by at most a part in
  2^24;
- `differ_iff`: `compare` lists exactly the accumulators where runtime and ideal differ;
- `within_one_iff`: its second answer is true exactly when no output is off by more than one;
- `product_error`: how far the float `fl (fl acc * fl s)` is from `acc * s`.

A float `x` is an integer here, of units small enough that every number at hand is one: `m32` is `M / K`, and `acc * m32`
is `acc * M` in units of `1 / K`. There is no least and no greatest exponent. So it is the arithmetic of 32-bit floats
where no result but 0 is below 2^-126 or above 2^128, which the caller sees to: with `2^-64 ≤ m32 ≤ 2^64` and 32-bit
accumulators it cannot happen.
-/

namespace Nfcxx.Arith.Requant

/-! ### To an integer, half to even -/

def rnd (n d : Int) : Int :=
  let q := n / d
  let r := n % d
  if 2 * r < d then q else if d < 2 * r then q + 1 else if q % 2 = 0 then q else q + 1

/-- `q` is an integer nearest to `n / d`, and the even one of two. -/
def IsRnd (n d q : Int) : Prop :=
  2 * (q * d) - d ≤ 2 * n ∧ 2 * n ≤ 2 * (q * d) + d ∧
    ((2 * n = 2 * (q * d) - d ∨ 2 * n = 2 * (q * d) + d) → q % 2 = 0)

theorem rnd_spec (n : Int) {d : Int} (hd : 0 < d) : IsRnd n d (rnd n d) := by
  have h1 := Int.mul_ediv_add_emod n d
  have h2 := Int.emod_nonneg n (show d ≠ 0 by omega)
  have h3 := Int.emod_lt_of_pos n hd
  rw [Int.mul_comm] at h1
  have h4 : (n / d + 1) * d = n / d * d + d := by rw [Int.add_mul, Int.one_mul]
  unfold rnd IsRnd
  simp only
  split
  · refine ⟨by omega, by omega, fun h => by omega⟩
  · split
    · rw [h4]; refine ⟨by omega, by omega, fun h => by omega⟩
    · split
      · refine ⟨by omega, by omega, fun _ => by assumption⟩
      · rw [h4]; refine ⟨by omega, by omega, fun _ => by omega⟩

theorem step {p q d : Int} (hd : 0 < d) (h : p < q) : p * d + d ≤ q * d := by
  have := Int.mul_le_mul_of_nonneg_right (show p + 1 ≤ q by omega) (Int.le_of_lt hd)
  rwa [Int.add_mul, Int.one_mul] at this

theorem isRnd_le {n n' d p q : Int} (hd : 0 < d) (hn : n ≤ n') (hp : IsRnd n d p) (hq : IsRnd n' d q) : p ≤ q := by
  refine Decidable.byContradiction fun hc => ?_
  have h := step hd (show q < p by omega)
  obtain ⟨a1, a2, a3⟩ := hp
  obtain ⟨b1, b2, b3⟩ := hq
  have hp2 := a3 (Or.inl (by omega))
  have hq2 := b3 (Or.inr (by omega))
  have h2 := step hd (show q + 1 < p by omega)
  rw [Int.add_mul, Int.one_mul] at h2
  omega

theorem rnd_unique {n d q : Int} (hd : 0 < d) (h : IsRnd n d q) : q = rnd n d :=
  Int.le_antisymm (isRnd_le hd (Int.le_refl _) h (rnd_spec n hd)) (isRnd_le hd (Int.le_refl _) (rnd_spec n hd) h)

theorem rnd_mono {n n' d : Int} (hd : 0 < d) (h : n ≤ n') : rnd n d ≤ rnd n' d :=
  isRnd_le hd h (rnd_spec n hd) (rnd_spec n' hd)

/-- When `n / d` is rounded to `t` or more. -/
theorem rnd_ge_iff (n t : Int) {d : Int} (hd : 0 < d) :
    t ≤ rnd n d ↔ (2 * t - 1) * d + (if t % 2 = 0 then 0 else 1) ≤ 2 * n := by
  have e : (2 * t - 1) * d = 2 * (t * d) - d := by rw [Int.sub_mul, Int.one_mul, Int.mul_assoc]
  obtain ⟨a1, a2, a3⟩ := rnd_spec n hd
  rw [e]
  constructor
  · intro h
    by_cases hh : t = rnd n d
    · rw [← hh] at a1 a2 a3
      split
      · omega
      · have : ¬ 2 * n = 2 * (t * d) - d := fun h' => by have := a3 (Or.inl h'); omega
        omega
    · have := step hd (show t < rnd n d by omega)
      split <;> omega
  · intro h
    refine Decidable.byContradiction fun hc => ?_
    have h1 := step hd (show rnd n d < t by omega)
    have h2 := a3
    have : (0 : Int) ≤ (if t % 2 = 0 then 0 else 1) := by split <;> omega
    have hq := a3 (Or.inr (by omega))
    by_cases ht : rnd n d + 1 = t
    · rw [ite_eq_right (by omega)] at h; omega
    · have h3 := step hd (show rnd n d + 1 < t by omega)
      rw [Int.add_mul, Int.one_mul] at h3; omega

/-! ### To 24 bits -/

/-- The least power of two, from `u` on, of which `a` is less than 2^24. -/
def ulp : Nat → Int → Int → Int
  | 0, _, u => u
  | n + 1, a, u => if a < 16777216 * u then u else ulp n a (2 * u)

theorem ulp_spec : ∀ (n : Nat) (a : Int) (s : Nat), a < 16777216 * 2 ^ (s + n) →
    ∃ k, s ≤ k ∧ ulp n a (2 ^ s) = 2 ^ k ∧ a < 16777216 * 2 ^ k ∧ (k = s ∨ 8388608 * 2 ^ k ≤ a)
  | 0, a, s, h => ⟨s, Nat.le_refl _, rfl, by simpa using h, Or.inl rfl⟩
  | n + 1, a, s, h => by
    unfold ulp
    split
    · exact ⟨s, Nat.le_refl _, rfl, by assumption, Or.inl rfl⟩
    · next hu =>
      have e : (2 : Int) * 2 ^ s = 2 ^ (s + 1) := by rw [Int.pow_succ, Int.mul_comm]
      rw [e]
      obtain ⟨k, h1, h2, h3, h4⟩ := ulp_spec n a (s + 1) (by rwa [show s + 1 + n = s + (n + 1) by omega])
      refine ⟨k, by omega, h2, h3, Or.inr ?_⟩
      rcases h4 with h4 | h4
      · rw [h4, ← e]; omega
      · exact h4

def unit (x : Int) : Int := let a := if x < 0 then -x else x; ulp a.toNat a 1

/-- The float nearest to `x`, half to even. -/
def fl (x : Int) : Int := let u := unit x; rnd x u * u

theorem two_pow_pos : ∀ k : Nat, (0 : Int) < 2 ^ k
  | 0 => by decide
  | k + 1 => by have := two_pow_pos k; rw [Int.pow_succ]; omega

theorem lt_two_pow : ∀ n : Nat, (n : Int) < 2 ^ n
  | 0 => by decide
  | n + 1 => by have := lt_two_pow n; have := two_pow_pos n; rw [Int.pow_succ]; omega

theorem two_pow_add (a : Nat) : ∀ b : Nat, (2 : Int) ^ (a + b) = 2 ^ a * 2 ^ b
  | 0 => by simp
  | b + 1 => by rw [← Nat.add_assoc, Int.pow_succ, Int.pow_succ, two_pow_add a b, Int.mul_assoc]

theorem unit_spec (x : Int) : ∃ k : Nat, unit x = 2 ^ k ∧
    x < 16777216 * 2 ^ k ∧ -x < 16777216 * 2 ^ k ∧ (k = 0 ∨ 8388608 * 2 ^ k ≤ x ∨ 8388608 * 2 ^ k ≤ -x) := by
  have key : ∀ a : Int, 0 ≤ a → a < 16777216 * 2 ^ (0 + a.toNat) := fun a ha => by
    have := lt_two_pow a.toNat
    rw [Int.toNat_of_nonneg ha] at this
    rw [Nat.zero_add]
    omega
  unfold unit
  simp only
  split
  · obtain ⟨k, _, h2, h3, h4⟩ := ulp_spec _ (-x) 0 (key (-x) (by omega))
    exact ⟨k, h2, by omega, h3, by omega⟩
  · obtain ⟨k, _, h2, h3, h4⟩ := ulp_spec _ x 0 (key x (by omega))
    exact ⟨k, h2, h3, by omega, by omega⟩

/-- A number of at most 24 bits, scaled. -/
def IsFloat (x : Int) : Prop := ∃ (m : Int) (e : Nat), -16777216 ≤ m ∧ m ≤ 16777216 ∧ x = m * 2 ^ e

theorem fl_float (x : Int) : IsFloat (fl x) := by
  obtain ⟨k, hu, h1, h2, _⟩ := unit_spec x
  have hp := two_pow_pos k
  obtain ⟨a1, a2, _⟩ := rnd_spec x hp
  refine ⟨rnd x (2 ^ k), k, ?_, ?_, by simp only [fl, hu]⟩
  · refine Decidable.byContradiction fun hc => ?_
    have := step hp (show rnd x (2 ^ k) < -16777216 by omega)
    omega
  · refine Decidable.byContradiction fun hc => ?_
    have := step hp (show 16777216 < rnd x (2 ^ k) by omega)
    omega

/-- Half a unit, at most. -/
theorem fl_half (x : Int) : 2 * fl x - unit x ≤ 2 * x ∧ 2 * x ≤ 2 * fl x + unit x := by
  obtain ⟨k, hu, _⟩ := unit_spec x
  obtain ⟨a1, a2, _⟩ := rnd_spec x (two_pow_pos k)
  simp only [fl, hu]
  exact ⟨a1, a2⟩

/-- In a tie the multiple of the unit is even. -/
theorem fl_even (x : Int) (h : 2 * x = 2 * fl x - unit x ∨ 2 * x = 2 * fl x + unit x) :
    ∃ m, m % 2 = 0 ∧ fl x = m * unit x := by
  obtain ⟨k, hu, _⟩ := unit_spec x
  obtain ⟨_, _, a3⟩ := rnd_spec x (two_pow_pos k)
  refine ⟨rnd x (unit x), ?_, rfl⟩
  rw [hu]
  apply a3
  simpa only [fl, hu] using h

/-- The distance of two numbers. -/
def dist (x y : Int) : Int := if x ≤ y then y - x else x - y

theorem near_multiple (x t : Int) (k : Nat) (hu : unit x = 2 ^ k) : dist (fl x) x ≤ dist (t * 2 ^ k) x := by
  have hp := two_pow_pos k
  have hh := fl_half x
  rw [hu] at hh
  have e : fl x = rnd x (2 ^ k) * 2 ^ k := by simp only [fl, hu]
  rcases Int.lt_trichotomy t (rnd x (2 ^ k)) with h | h | h
  · have := step hp h
    unfold dist; rw [e] at hh ⊢; split <;> split <;> omega
  · rw [h, ← e]; exact Int.le_refl _
  · have := step hp h
    unfold dist; rw [e] at hh ⊢; split <;> split <;> omega

theorem fl_nearest (x : Int) {y : Int} (hy : IsFloat y) : dist (fl x) x ≤ dist y x := by
  obtain ⟨k, hu, h1, h2, h3⟩ := unit_spec x
  obtain ⟨m, e, m1, m2, rfl⟩ := hy
  by_cases hek : k ≤ e
  · have : m * 2 ^ e = m * 2 ^ (e - k) * 2 ^ k := by
      rw [Int.mul_assoc, ← two_pow_add, Nat.sub_add_cancel hek]
    rw [this]
    exact near_multiple x _ k hu
  · have hk : k = e + 1 + (k - e - 1) := by omega
    have hq := two_pow_pos e
    have hpow : 2 * (2 : Int) ^ e ≤ 2 ^ k := by
      have h : (1 : Int) ≤ 2 ^ (k - e - 1) := two_pow_pos _
      have := Int.mul_le_mul_of_nonneg_left h (show (0 : Int) ≤ 2 ^ (e + 1) by exact Int.le_of_lt (two_pow_pos _))
      rw [← two_pow_add, ← hk, Int.mul_one, Int.pow_succ] at this
      omega
    have b1 := Int.mul_le_mul_of_nonneg_right m2 (Int.le_of_lt hq)
    have b2 := Int.mul_le_mul_of_nonneg_right m1 (Int.le_of_lt hq)
    have n1 := near_multiple x 8388608 k hu
    have n2 := near_multiple x (-8388608) k hu
    unfold dist at *
    rcases h3 with h3 | h3 | h3
    · omega
    · refine Int.le_trans n1 ?_
      split <;> split <;> omega
    · refine Int.le_trans n2 ?_
      split <;> split <;> omega

theorem fl_mono {x y : Int} (h : x ≤ y) : fl x ≤ fl y := by
  by_cases e : x = y
  · rw [e]; exact Int.le_refl _
  have h1 := fl_nearest x (fl_float y)
  have h2 := fl_nearest y (fl_float x)
  unfold dist at h1 h2
  split at h1 <;> split at h1 <;> split at h2 <;> split at h2 <;> omega

/-- A part in 2^24, at most. -/
theorem fl_error (x : Int) : 16777216 * dist (fl x) x ≤ dist 0 x := by
  obtain ⟨k, hu, h1, h2, h3⟩ := unit_spec x
  have hh := fl_half x
  have hp := two_pow_pos k
  rw [hu] at hh
  rcases h3 with h3 | h3 | h3
  · subst h3
    simp only [Int.pow_zero] at *
    unfold dist; split <;> split <;> omega
  · unfold dist; split <;> split <;> omega
  · unfold dist; split <;> split <;> omega

theorem fl_of_float {x : Int} (h : IsFloat x) : fl x = x := by
  have := fl_nearest x h
  unfold dist at this
  split at this <;> split at this <;> omega

/-! ### The error of a product

`a` is within `p / d` of `b` when `d * |a - b| ≤ p * |b|`. -/

def Within (p d : Nat) (a b : Int) : Prop := d * (a - b).natAbs ≤ p * b.natAbs

theorem within_fl (x : Int) : Within 1 16777216 (fl x) x := by
  have := fl_error x
  unfold dist at this
  unfold Within
  split at this <;> split at this <;> omega

theorem within_size {p d : Nat} {a b : Int} (h : Within p d a b) : d * a.natAbs ≤ (d + p) * b.natAbs := by
  have h1 : a.natAbs ≤ (a - b).natAbs + b.natAbs := by omega
  have h2 := Nat.mul_le_mul_left d h1
  unfold Within at h
  rw [Nat.mul_add] at h2
  rw [Nat.add_mul]
  omega

theorem within_mul {p q d e : Nat} {a b x y : Int} (h1 : Within p d a b) (h2 : Within q e x y) :
    Within (p * (e + q) + d * q) (d * e) (a * x) (b * y) := by
  have h3 := within_size h2
  unfold Within at *
  have e1 : a * x - b * y = (a - b) * x + b * (x - y) := by rw [Int.sub_mul, Int.mul_sub]; omega
  have t1 : (a * x - b * y).natAbs ≤ (a - b).natAbs * x.natAbs + b.natAbs * (x - y).natAbs := by
    rw [e1, ← Int.natAbs_mul, ← Int.natAbs_mul]; omega
  have t2 := Nat.mul_le_mul_left (d * e) t1
  have t3 := Nat.mul_le_mul h1 h3
  have t4 := Nat.mul_le_mul_left (d * b.natAbs) h2
  have s1 : d * e * ((a - b).natAbs * x.natAbs + b.natAbs * (x - y).natAbs) =
      d * (a - b).natAbs * (e * x.natAbs) + d * b.natAbs * (e * (x - y).natAbs) := by
    rw [Nat.mul_add]; simp only [Nat.mul_assoc, Nat.mul_left_comm, Nat.mul_comm]
  have s2 : (p * (e + q) + d * q) * (b * y).natAbs = p * b.natAbs * ((e + q) * y.natAbs) + d * b.natAbs * (q * y.natAbs) := by
    rw [Int.natAbs_mul, Nat.add_mul]; simp only [Nat.mul_assoc, Nat.mul_left_comm, Nat.mul_comm]
  omega

theorem within_trans {p q d e : Nat} {a b x : Int} (h1 : Within p d a b) (h2 : Within q e b x) :
    Within (p * (e + q) + d * q) (d * e) a x := by
  have h3 := within_size h2
  unfold Within at *
  have t1 : (a - x).natAbs ≤ (a - b).natAbs + (b - x).natAbs := by omega
  have t2 := Nat.mul_le_mul_left (d * e) t1
  have t3 := Nat.mul_le_mul_left e h1
  have t4 := Nat.mul_le_mul_left p h3
  have t5 := Nat.mul_le_mul_left d h2
  have s1 : d * e * ((a - b).natAbs + (b - x).natAbs) = e * (d * (a - b).natAbs) + d * (e * (b - x).natAbs) := by
    rw [Nat.mul_add]; simp only [Nat.mul_assoc, Nat.mul_left_comm, Nat.mul_comm]
  have s2 : (p * (e + q) + d * q) * x.natAbs = p * ((e + q) * x.natAbs) + d * (q * x.natAbs) := by
    rw [Nat.add_mul]; simp only [Nat.mul_assoc]
  have s3 : e * (p * b.natAbs) = p * (e * b.natAbs) := Nat.mul_left_comm _ _ _
  omega

/-- The relative error of `fl (fl acc * fl s)`, as a fraction, for accumulators of a size up to `top`. -/
def productError (top : Nat) : Nat × Nat :=
  let p := if top ≤ 16777216 then 0 else 1 -- the first rounding does nothing to a small number
  let d := 16777216 * 16777216
  let q := p * (16777216 + 1) + 16777216
  (1 * (d + q) + 16777216 * q, 16777216 * d)

theorem product_error {top : Nat} {acc : Int} (h : acc.natAbs ≤ top) (s : Int) :
    Within (productError top).1 (productError top).2 (fl (fl acc * fl s)) (acc * s) := by
  have h1 : Within (if top ≤ 16777216 then 0 else 1) 16777216 (fl acc) acc := by
    split
    · rw [fl_of_float ⟨acc, 0, by omega, by omega, by simp⟩]; simp [Within]
    · exact within_fl acc
  have h2 := within_trans (within_fl (fl acc * fl s)) (within_mul h1 (within_fl s))
  simpa only [productError, Nat.mul_one] using h2

/-! ### The two outputs -/

structure Scale where
  /-- The runtime's multiplier is `M / K`. -/
  M : Int
  K : Int
  /-- The exact one is `P / Q`. -/
  P : Int
  Q : Int
  zy : Int
  qmin : Int
  qmax : Int

def Scale.Ok (c : Scale) : Prop := 0 ≤ c.M ∧ 0 < c.K ∧ 0 < c.P ∧ 0 < c.Q ∧ c.qmin < c.qmax

def clamp (c : Scale) (v : Int) : Int := if v < c.qmin then c.qmin else if c.qmax < v then c.qmax else v

def float (c : Scale) (acc : Int) : Int := rnd (fl (fl acc * c.M)) c.K + c.zy
def exact (c : Scale) (acc : Int) : Int := rnd (acc * c.P) c.Q + c.zy

/-- What the runtime gives. -/
def runtime (c : Scale) (acc : Int) : Int := clamp c (float c acc)
/-- What is meant. -/
def ideal (c : Scale) (acc : Int) : Int := clamp c (exact c acc)

theorem float_mono {c : Scale} (hc : c.Ok) {x y : Int} (h : x ≤ y) : float c x ≤ float c y := by
  have := rnd_mono hc.2.1 (fl_mono (Int.mul_le_mul_of_nonneg_right (fl_mono h) hc.1))
  unfold float; omega

theorem clamp_ge {c : Scale} {v j : Int} (h1 : c.qmin < j) (h2 : j ≤ c.qmax) : j ≤ clamp c v ↔ j ≤ v := by
  unfold clamp; split
  · omega
  · split <;> omega

theorem clamp_range {c : Scale} (h : c.qmin < c.qmax) (v : Int) : c.qmin ≤ clamp c v ∧ clamp c v ≤ c.qmax := by
  unfold clamp; split
  · omega
  · split <;> omega

/-! ### Where an output reaches a level -/

/-- The first number in `[a, b)` where `p` holds, or `b`, for a `p` that keeps holding. -/
def bisect (p : Int → Bool) : Nat → Int → Int → Int
  | 0, a, _ => a
  | n + 1, a, b =>
    if a < b then
      let m := (a + b) / 2
      if p m then bisect p n a m else bisect p n (m + 1) b
    else a

/-- `t` cuts `[a, b)`: `p` holds from `t` on. -/
def Cuts (p : Int → Bool) (a b t : Int) : Prop := a ≤ t ∧ t ≤ b ∧ ∀ x, a ≤ x → x < b → (p x = true ↔ t ≤ x)

theorem bisect_cuts {p : Int → Bool} (hp : ∀ x y, x ≤ y → p x = true → p y = true) :
    ∀ (n : Nat) (a b : Int), a ≤ b → b - a ≤ n → Cuts p a b (bisect p n a b)
  | 0, a, b, h, hn => ⟨Int.le_refl _, h, fun x h1 h2 => by simp at hn; omega⟩
  | n + 1, a, b, h, hn => by
    unfold bisect
    split
    · next hab =>
      simp only
      split
      · next hm =>
        obtain ⟨h1, h2, h3⟩ := bisect_cuts hp n a ((a + b) / 2) (by omega) (by omega)
        refine ⟨h1, by omega, fun x hx1 hx2 => ?_⟩
        by_cases hx : x < (a + b) / 2
        · exact h3 x hx1 hx
        · exact ⟨fun _ => by omega, fun _ => hp _ _ (by omega) hm⟩
      · next hm =>
        obtain ⟨h1, h2, h3⟩ := bisect_cuts hp n ((a + b) / 2 + 1) b (by omega) (by omega)
        refine ⟨by omega, h2, fun x hx1 hx2 => ?_⟩
        by_cases hx : (a + b) / 2 < x
        · exact h3 x (by omega) hx2
        · exact ⟨fun hpx => absurd (hp _ _ (by omega) hpx) hm, fun _ => by omega⟩
    · exact ⟨Int.le_refl _, h, fun x h1 h2 => by omega⟩

/-- The first accumulator in `[lo, hi]` whose exact output is `j` or more, or `hi + 1`. -/
def exactFrom (c : Scale) (lo hi j : Int) : Int :=
  let t := j - c.zy
  let v := -((-((2 * t - 1) * c.Q + (if t % 2 = 0 then 0 else 1))) / (2 * c.P))
  if v < lo then lo else if hi + 1 < v then hi + 1 else v

theorem exactFrom_cuts {c : Scale} (hc : c.Ok) {lo hi : Int} (h : lo ≤ hi + 1) (j : Int) :
    Cuts (fun x => decide (j ≤ exact c x)) lo (hi + 1) (exactFrom c lo hi j) := by
  have key : ∀ x, j ≤ exact c x ↔
      -((-((2 * (j - c.zy) - 1) * c.Q + (if (j - c.zy) % 2 = 0 then 0 else 1))) / (2 * c.P)) ≤ x := fun x => by
    have h1 := rnd_ge_iff (x * c.P) (j - c.zy) hc.2.2.2.1
    have h2 := Int.le_ediv_iff_mul_le (a := -x)
      (b := -((2 * (j - c.zy) - 1) * c.Q + (if (j - c.zy) % 2 = 0 then 0 else 1))) (show 0 < 2 * c.P by have := hc.2.2.1; omega)
    have h3 : -x * (2 * c.P) = -(2 * (x * c.P)) := by rw [Int.neg_mul, Int.mul_left_comm]
    rw [h3] at h2
    unfold exact
    constructor
    · intro hj
      have := h2.2 (by have := h1.1 (by omega); omega)
      omega
    · intro hj
      have := h1.2 (by have := h2.1 (by omega); omega)
      omega
  unfold exactFrom Cuts
  simp only [decide_eq_true_eq, key]
  generalize -((-((2 * (j - c.zy) - 1) * c.Q + (if (j - c.zy) % 2 = 0 then 0 else 1))) / (2 * c.P)) = v
  split
  · exact ⟨Int.le_refl _, h, fun x _ _ => by omega⟩
  · split
    · exact ⟨h, Int.le_refl _, fun x _ _ => by omega⟩
    · exact ⟨by omega, by omega, fun x _ _ => Iff.rfl⟩

/-- The same for the runtime's output. Most often it is where the exact output gets there, `t`. -/
def floatFrom (c : Scale) (lo hi j t : Int) : Int :=
  if (t = hi + 1 ∨ j ≤ float c t) ∧ (t = lo ∨ float c (t - 1) < j) then t
  else bisect (fun x => decide (j ≤ float c x)) (hi + 1 - lo).toNat lo (hi + 1)

theorem floatFrom_cuts {c : Scale} (hc : c.Ok) {lo hi : Int} (h : lo ≤ hi + 1) (j t : Int) (h1 : lo ≤ t) (h2 : t ≤ hi + 1) :
    Cuts (fun x => decide (j ≤ float c x)) lo (hi + 1) (floatFrom c lo hi j t) := by
  unfold floatFrom
  split
  · next hh =>
    refine ⟨h1, h2, fun x hx1 hx2 => ?_⟩
    simp only [decide_eq_true_eq]
    constructor
    · intro hj
      refine Decidable.byContradiction fun hlt => ?_
      have := float_mono hc (show x ≤ t - 1 by omega)
      omega
    · intro ht
      have := float_mono hc ht
      omega
  · refine bisect_cuts (fun x y hxy hx => ?_) _ _ _ h (by omega)
    simp only [decide_eq_true_eq] at *
    have := float_mono hc hxy
    omega

/-! ### The comparison -/

/-- Where the runtime's output and the exact one reach the level `qmin + 1 + i`. -/
def cuts (c : Scale) (lo hi : Int) (i : Nat) : Int × Int :=
  let j := c.qmin + 1 + i
  let t := exactFrom c lo hi j
  (floatFrom c lo hi j t, t)

def addGap (p : Int × Int) (out : List (Int × Int)) : List (Int × Int) :=
  if p.1 < p.2 then (p.1, p.2 - 1) :: out else if p.2 < p.1 then (p.2, p.1 - 1) :: out else out

/-- From the level below that of `next` down. -/
def loop (c : Scale) (lo hi : Int) : Nat → Int × Int → List (Int × Int) → Bool → List (Int × Int) × Bool
  | 0, _, out, one => (out, one)
  | n + 1, next, out, one =>
    let p := cuts c lo hi n
    loop c lo hi n p (addGap p out) (one && decide (p.2 ≤ next.1) && decide (p.1 ≤ next.2))

/-- Intervals `(a, b)`, ends included, with all the accumulators in `[lo, hi]` where the runtime's output is not the ideal
one, and whether it is never off by more than one. -/
def compare (c : Scale) (lo hi : Int) : List (Int × Int) × Bool :=
  let n := (c.qmax - c.qmin - 1).toNat
  let p := cuts c lo hi n
  loop c lo hi n p (addGap p []) true

def InGaps (x : Int) (l : List (Int × Int)) : Prop := ∃ g ∈ l, g.1 ≤ x ∧ x ≤ g.2

/-- `x` is between the two cuts of `p`. -/
def Between (x : Int) (p : Int × Int) : Prop := (p.1 ≤ x ∧ x < p.2) ∨ (p.2 ≤ x ∧ x < p.1)

theorem inGaps_addGap (x : Int) (p : Int × Int) (out : List (Int × Int)) :
    InGaps x (addGap p out) ↔ Between x p ∨ InGaps x out := by
  have cons : ∀ g : Int × Int, InGaps x (g :: out) ↔ (g.1 ≤ x ∧ x ≤ g.2) ∨ InGaps x out := fun g => by
    simp only [InGaps, List.mem_cons]
    constructor
    · rintro ⟨g', rfl | h, h'⟩
      · exact Or.inl h'
      · exact Or.inr ⟨g', h, h'⟩
    · rintro (h | ⟨g', h, h'⟩)
      · exact ⟨g, Or.inl rfl, h⟩
      · exact ⟨g', Or.inr h, h'⟩
  unfold addGap Between
  split
  · rw [cons]; simp only; constructor
    · rintro (h | h)
      · exact Or.inl (Or.inl (by omega))
      · exact Or.inr h
    · rintro ((h | h) | h)
      · exact Or.inl (by omega)
      · omega
      · exact Or.inr h
  · split
    · rw [cons]; simp only; constructor
      · rintro (h | h)
        · exact Or.inl (Or.inr (by omega))
        · exact Or.inr h
      · rintro ((h | h) | h)
        · omega
        · exact Or.inl (by omega)
        · exact Or.inr h
    · constructor
      · exact Or.inr
      · rintro ((h | h) | h)
        · omega
        · omega
        · exact h

theorem loop_gaps (c : Scale) (lo hi x : Int) : ∀ (n : Nat) (next : Int × Int) (out : List (Int × Int)) (one : Bool),
    InGaps x (loop c lo hi n next out one).1 ↔ (∃ i, i < n ∧ Between x (cuts c lo hi i)) ∨ InGaps x out
  | 0, _, _, _ => by simp [loop]
  | n + 1, next, out, one => by
    simp only [loop, loop_gaps c lo hi x n, inGaps_addGap]
    constructor
    · rintro (⟨i, h1, h2⟩ | h | h)
      · exact Or.inl ⟨i, by omega, h2⟩
      · exact Or.inl ⟨n, by omega, h⟩
      · exact Or.inr h
    · rintro (⟨i, h1, h2⟩ | h)
      · by_cases hi : i = n
        · subst hi; exact Or.inr (Or.inl h2)
        · exact Or.inl ⟨i, by omega, h2⟩
      · exact Or.inr (Or.inr h)

theorem loop_one (c : Scale) (lo hi : Int) : ∀ (n : Nat) (out : List (Int × Int)) (one : Bool),
    (loop c lo hi n (cuts c lo hi n) out one).2 = true ↔ one = true ∧ ∀ i, i < n →
      (cuts c lo hi i).2 ≤ (cuts c lo hi (i + 1)).1 ∧ (cuts c lo hi i).1 ≤ (cuts c lo hi (i + 1)).2
  | 0, _, _ => by simp [loop]
  | n + 1, out, one => by
    simp only [loop, loop_one c lo hi n, Bool.and_eq_true, decide_eq_true_eq]
    constructor
    · rintro ⟨⟨⟨h1, h2⟩, h3⟩, h4⟩
      refine ⟨h1, fun i hi => ?_⟩
      by_cases e : i = n
      · subst e; exact ⟨h2, h3⟩
      · exact h4 i (by omega)
    · rintro ⟨h1, h2⟩
      exact ⟨⟨⟨h1, (h2 n (by omega)).1⟩, (h2 n (by omega)).2⟩, fun i hi => h2 i (by omega)⟩

section
variable {c : Scale} (hc : c.Ok) {lo hi : Int} (h : lo ≤ hi)
include hc h

theorem cuts_exact {x : Int} (h1 : lo ≤ x) (h2 : x ≤ hi) (i : Nat) :
    c.qmin + 1 + i ≤ exact c x ↔ (cuts c lo hi i).2 ≤ x := by
  have := (exactFrom_cuts hc (show lo ≤ hi + 1 by omega) (c.qmin + 1 + i)).2.2 x h1 (by omega)
  simpa only [decide_eq_true_eq, cuts] using this

theorem cuts_float {x : Int} (h1 : lo ≤ x) (h2 : x ≤ hi) (i : Nat) :
    c.qmin + 1 + i ≤ float c x ↔ (cuts c lo hi i).1 ≤ x := by
  obtain ⟨a, b, _⟩ := exactFrom_cuts hc (show lo ≤ hi + 1 by omega) (c.qmin + 1 + i)
  have := (floatFrom_cuts hc (show lo ≤ hi + 1 by omega) (c.qmin + 1 + i) _ a b).2.2 x h1 (by omega)
  simpa only [decide_eq_true_eq, cuts] using this

theorem cuts_range (i : Nat) : (lo ≤ (cuts c lo hi i).1 ∧ (cuts c lo hi i).1 ≤ hi + 1) ∧
    (lo ≤ (cuts c lo hi i).2 ∧ (cuts c lo hi i).2 ≤ hi + 1) := by
  obtain ⟨a, b, _⟩ := exactFrom_cuts hc (show lo ≤ hi + 1 by omega) (c.qmin + 1 + i)
  obtain ⟨a', b', _⟩ := floatFrom_cuts hc (show lo ≤ hi + 1 by omega) (c.qmin + 1 + i) _ a b
  exact ⟨⟨a', b'⟩, a, b⟩

/-- The intervals hold exactly the accumulators where the runtime gives another output than the ideal one. -/
theorem differ_iff {x : Int} (h1 : lo ≤ x) (h2 : x ≤ hi) : InGaps x (compare c lo hi).1 ↔ runtime c x ≠ ideal c x := by
  have hq := hc.2.2.2.2
  have hall : InGaps x (compare c lo hi).1 ↔ ∃ i : Nat, (i : Int) < c.qmax - c.qmin ∧ Between x (cuts c lo hi i) := by
    simp only [compare, loop_gaps, inGaps_addGap]
    constructor
    · rintro (⟨i, a, b⟩ | b | ⟨g, hg, _⟩)
      · exact ⟨i, by omega, b⟩
      · exact ⟨_, by omega, b⟩
      · cases hg
    · rintro ⟨i, a, b⟩
      by_cases e : i = (c.qmax - c.qmin - 1).toNat
      · subst e; exact Or.inr (Or.inl b)
      · exact Or.inl ⟨i, by omega, b⟩
  rw [hall]
  have r1 := clamp_range hq (float c x)
  have r2 := clamp_range hq (exact c x)
  constructor
  · rintro ⟨i, a, b⟩ heq
    have e1 := cuts_exact hc h h1 h2 i
    have e2 := cuts_float hc h h1 h2 i
    have c1 := clamp_ge (c := c) (v := float c x) (j := c.qmin + 1 + i) (by omega) (by omega)
    have c2 := clamp_ge (c := c) (v := exact c x) (j := c.qmin + 1 + i) (by omega) (by omega)
    unfold runtime ideal at heq
    rw [heq] at c1
    unfold Between at b
    omega
  · intro hne
    unfold runtime ideal at hne
    -- the greater of the two outputs is a level that only one reaches
    by_cases hlt : clamp c (float c x) < clamp c (exact c x)
    · refine ⟨(clamp c (exact c x) - c.qmin - 1).toNat, by omega, ?_⟩
      have e1 := cuts_exact hc h h1 h2 (clamp c (exact c x) - c.qmin - 1).toNat
      have e2 := cuts_float hc h h1 h2 (clamp c (exact c x) - c.qmin - 1).toNat
      rw [show c.qmin + 1 + ((clamp c (exact c x) - c.qmin - 1).toNat : Int) = clamp c (exact c x) by omega] at e1 e2
      have c1 := clamp_ge (c := c) (v := float c x) (j := clamp c (exact c x)) (by omega) (by omega)
      have c2 := clamp_ge (c := c) (v := exact c x) (j := clamp c (exact c x)) (by omega) (by omega)
      unfold Between; omega
    · refine ⟨(clamp c (float c x) - c.qmin - 1).toNat, by omega, ?_⟩
      have e1 := cuts_exact hc h h1 h2 (clamp c (float c x) - c.qmin - 1).toNat
      have e2 := cuts_float hc h h1 h2 (clamp c (float c x) - c.qmin - 1).toNat
      rw [show c.qmin + 1 + ((clamp c (float c x) - c.qmin - 1).toNat : Int) = clamp c (float c x) by omega] at e1 e2
      have c1 := clamp_ge (c := c) (v := float c x) (j := clamp c (float c x)) (by omega) (by omega)
      have c2 := clamp_ge (c := c) (v := exact c x) (j := clamp c (float c x)) (by omega) (by omega)
      unfold Between; omega

theorem within_one_iff : (compare c lo hi).2 = true ↔
    ∀ x, lo ≤ x → x ≤ hi → runtime c x ≤ ideal c x + 1 ∧ ideal c x ≤ runtime c x + 1 := by
  have hq := hc.2.2.2.2
  simp only [compare, loop_one, true_and]
  constructor
  · intro hall x h1 h2
    have r1 := clamp_range hq (float c x)
    have r2 := clamp_range hq (exact c x)
    unfold runtime ideal
    constructor
    · refine Decidable.byContradiction fun hc' => ?_
      generalize hi' : (clamp c (exact c x) - c.qmin).toNat = i
      have hs := hall i (by omega)
      have e1 := cuts_exact hc h h1 h2 i
      have e2 := cuts_float hc h h1 h2 (i + 1)
      have c1 := clamp_ge (c := c) (v := float c x) (j := c.qmin + 1 + ((i + 1 : Nat) : Int)) (by omega) (by omega)
      have c2 := clamp_ge (c := c) (v := exact c x) (j := c.qmin + 1 + i) (by omega) (by omega)
      omega
    · refine Decidable.byContradiction fun hc' => ?_
      generalize hi' : (clamp c (float c x) - c.qmin).toNat = i
      have hs := hall i (by omega)
      have e1 := cuts_float hc h h1 h2 i
      have e2 := cuts_exact hc h h1 h2 (i + 1)
      have c1 := clamp_ge (c := c) (v := exact c x) (j := c.qmin + 1 + ((i + 1 : Nat) : Int)) (by omega) (by omega)
      have c2 := clamp_ge (c := c) (v := float c x) (j := c.qmin + 1 + i) (by omega) (by omega)
      omega
  · intro hall i hi'
    have ra := cuts_range hc h i
    have rb := cuts_range hc h (i + 1)
    constructor
    · refine Decidable.byContradiction fun hlt => ?_
      have hx := hall (cuts c lo hi (i + 1)).1 rb.1.1 (by omega)
      have e1 := cuts_exact hc h rb.1.1 (show (cuts c lo hi (i + 1)).1 ≤ hi by omega) i
      have e2 := cuts_float hc h rb.1.1 (show (cuts c lo hi (i + 1)).1 ≤ hi by omega) (i + 1)
      unfold runtime ideal at hx
      have c1 := clamp_ge (c := c) (v := float c (cuts c lo hi (i + 1)).1) (j := c.qmin + 1 + ((i + 1 : Nat) : Int)) (by omega) (by omega)
      have c2 := clamp_ge (c := c) (v := exact c (cuts c lo hi (i + 1)).1) (j := c.qmin + 1 + i) (by omega) (by omega)
      omega
    · refine Decidable.byContradiction fun hlt => ?_
      have hx := hall (cuts c lo hi (i + 1)).2 rb.2.1 (by omega)
      have e1 := cuts_float hc h rb.2.1 (show (cuts c lo hi (i + 1)).2 ≤ hi by omega) i
      have e2 := cuts_exact hc h rb.2.1 (show (cuts c lo hi (i + 1)).2 ≤ hi by omega) (i + 1)
      unfold runtime ideal at hx
      have c1 := clamp_ge (c := c) (v := exact c (cuts c lo hi (i + 1)).2) (j := c.qmin + 1 + ((i + 1 : Nat) : Int)) (by omega) (by omega)
      have c2 := clamp_ge (c := c) (v := float c (cuts c lo hi (i + 1)).2) (j := c.qmin + 1 + i) (by omega) (by omega)
      omega

end

end Nfcxx.Arith.Requant
