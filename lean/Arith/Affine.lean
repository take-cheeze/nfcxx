import Autograd.Algebra

/-!
Two layers that are weighted sums of the same inputs: how far apart their outputs can be.

A Conv, MatMul or Gemm with constant weights gives, for each output element, `Σ w_k * x_k + b`. A BatchNormalization, Mul
or Add with constants after it does `y * s + t` for each channel. Fusing them changes the weights and the bias, and
rounds them. `near` takes both layers and decides whether the outputs are within `tol` of each other for every input in
a box, or for every input at all.

Numbers are `m / 2^e`, which every float is, and nothing is rounded here. `near_correct` holds in every ordered
commutative ring that has the integers and a half; the real numbers are one.
-/

namespace Nfcxx.Arith.Affine
open Nfcxx.Autograd

/-- An ordered commutative ring with the integers and a half. -/
class Reals (R : Type) extends CRing R where
  le : R → R → Prop
  cast : Int → R
  half : R
  le_refl : ∀ a, le a a
  le_trans : ∀ a b c, le a b → le b c → le a c
  add_le : ∀ a b c d, le a b → le c d → le (add a c) (add b d)
  mul_le : ∀ a b c, le zero c → le a b → le (mul c a) (mul c b)
  cast_zero : cast 0 = zero
  cast_add : ∀ m n, cast (m + n) = add (cast m) (cast n)
  cast_mul : ∀ m n, cast (m * n) = mul (cast m) (cast n)
  cast_nonneg : ∀ m, 0 ≤ m → le zero (cast m)
  half_nonneg : le zero half
  two_half : mul (cast 2) half = one

/-- `m / 2^e` -/
structure Dyad where
  m : Int
  e : Nat

def times (a b : Dyad) : Dyad := ⟨a.m * b.m, a.e + b.e⟩
def scaleUp (m : Int) (k : Nat) : Int := if k = 0 then m else m * Int.ofNat (2 ^ k)
def plus (a b : Dyad) : Dyad :=
  if a.e ≤ b.e then ⟨scaleUp a.m (b.e - a.e) + b.m, b.e⟩ else ⟨a.m + scaleUp b.m (a.e - b.e), a.e⟩
def minus (a : Dyad) : Dyad := ⟨-a.m, a.e⟩
def less0 (a : Dyad) : Bool := decide (a.m < 0)
def atMost (a b : Dyad) : Bool := !less0 (plus b (minus a))

/-- `y * s + t` after `y * S + T`, all in one: for a list of them, the first applied first. -/
def compose : List (Dyad × Dyad) → Dyad → Dyad → Dyad × Dyad
  | [], s, t => (s, t)
  | (s', t') :: ps, s, t => compose ps (times s s') (plus (times t s') t')

/-- The least and greatest value of `Σ (s * w_k - s' * w'_k) * x_k`, on top of `l` and `u`. -/
def spread (s s' lo hi : Dyad) : List (Dyad × Dyad) → Dyad → Dyad → Dyad × Dyad
  | [], l, u => (l, u)
  | (w, w') :: ws, l, u =>
    let d := plus (times s w) (minus (times s' w'))
    if d.m = 0 then spread s s' lo hi ws l u
    else if less0 d then spread s s' lo hi ws (plus l (times d hi)) (plus u (times d lo))
    else spread s s' lo hi ws (plus l (times d lo)) (plus u (times d hi))

/-- Every weight is the same. -/
def equalWeights (s s' : Dyad) : List (Dyad × Dyad) → Bool
  | [] => true
  | (w, w') :: ws => if (plus (times s w) (minus (times s' w'))).m = 0 then equalWeights s s' ws else false

/-- The weights of both layers, their biases, and what comes after each. -/
structure Pair where
  weights : List (Dyad × Dyad)
  bias : Dyad
  bias' : Dyad
  post : List (Dyad × Dyad)
  post' : List (Dyad × Dyad)

def one : Dyad := ⟨1, 0⟩
def zero : Dyad := ⟨0, 0⟩

def inside (tol : Dyad) (r : Dyad × Dyad) : Bool := if atMost (minus tol) r.1 then atMost r.2 tol else false

/-- The outputs are within `tol`, for all inputs in the box (`none`: for all inputs). -/
def near (tol : Dyad) (box : Option (Dyad × Dyad)) (p : Pair) : Bool :=
  let f := compose p.post one zero
  let g := compose p.post' one zero
  let c := plus (plus (times p.bias f.1) f.2) (minus (plus (times p.bias' g.1) g.2))
  match box with
  | some (lo, hi) => inside tol (spread f.1 g.1 lo hi p.weights c c)
  | none => if equalWeights f.1 g.1 p.weights then inside tol (c, c) else false

/-! ### What it means -/

section
variable {R : Type} [Reals R]

local instance : LE R := ⟨Reals.le⟩

def power : Nat → R
  | 0 => 1
  | e + 1 => Reals.half * power e

def val (a : Dyad) : R := Reals.cast a.m * power a.e

/-- `Σ w_k * x_k`; `pick` says which layer's weights. -/
def weighted (pick : Dyad × Dyad → Dyad) : List (Dyad × Dyad) → List R → R
  | w :: ws, x :: xs => val (pick w) * x + weighted pick ws xs
  | _, _ => 0

/-- The operators after the layer, the first first. -/
def after : List (Dyad × Dyad) → R → R
  | [], y => y
  | (s, t) :: ps, y => after ps (y * val s + val t)

def output (p : Pair) (xs : List R) : R := after p.post (weighted Prod.fst p.weights xs + val p.bias)
def output' (p : Pair) (xs : List R) : R := after p.post' (weighted Prod.snd p.weights xs + val p.bias')

/-! ### Proofs -/

theorem le_refl (a : R) : a ≤ a := Reals.le_refl a
theorem le_trans {a b c : R} (h : a ≤ b) (h' : b ≤ c) : a ≤ c := Reals.le_trans a b c h h'
theorem add_le {a b c d : R} (h : a ≤ b) (h' : c ≤ d) : a + c ≤ b + d := Reals.add_le a b c d h h'
theorem mul_le {a b c : R} (h : 0 ≤ c) (h' : a ≤ b) : c * a ≤ c * b := Reals.mul_le a b c h h'
theorem cast_mul (m n : Int) : (Reals.cast (m * n) : R) = Reals.cast m * Reals.cast n := Reals.cast_mul m n
theorem cast_add (m n : Int) : (Reals.cast (m + n) : R) = Reals.cast m + Reals.cast n := Reals.cast_add m n
theorem two_half : (Reals.cast 2 : R) * Reals.half = 1 := Reals.two_half
theorem rone_mul (a : R) : 1 * a = a := by rw [rmul_comm, rmul_one]

theorem neg_zero : -(0 : R) = 0 := by
  have := radd_neg (0 : R)
  rwa [rzero_add] at this

theorem neg_le {a b : R} (h : a ≤ b) : -b ≤ -a := by
  have := add_le h (le_refl (-a + -b))
  have e1 : a + (-a + -b) = -b := by rw [← radd_assoc, radd_neg, rzero_add]
  have e2 : b + (-a + -b) = -a := by rw [radd_left_comm, radd_neg, radd_zero]
  rwa [e1, e2] at this

theorem power_add (a b : Nat) : (power (a + b) : R) = power a * power b := by
  induction a with
  | zero => rw [Nat.zero_add]; exact (rone_mul _).symm
  | succ a ih => rw [Nat.succ_add]; simp only [power]; rw [ih, rmul_assoc]

theorem power_nonneg (e : Nat) : (0 : R) ≤ power e := by
  induction e with
  | zero =>
    have h : (0 : R) ≤ Reals.cast 2 * Reals.half := by
      have := mul_le (R := R) (Reals.cast_nonneg 2 (by decide)) Reals.half_nonneg
      have e : (Reals.cast 2 : R) * CRing.zero = 0 := rmul_zero _
      rwa [e] at this
    rwa [two_half] at h
  | succ e ih =>
    have := mul_le (R := R) Reals.half_nonneg ih
    rwa [rmul_zero] at this

theorem val_times (a b : Dyad) : (val (times a b) : R) = val a * val b := by
  simp only [val, times, power_add, cast_mul]
  rw [rmul_assoc, rmul_assoc, rmul_left_comm (Reals.cast b.m)]

theorem val_scaleUp (m : Int) (k e : Nat) :
    (Reals.cast (scaleUp m k) : R) * power (k + e) = Reals.cast m * power e := by
  have key : ∀ k : Nat, (Reals.cast (m * Int.ofNat (2 ^ k)) : R) * power (k + e) = Reals.cast m * power e := by
    intro k
    induction k with
    | zero => simp
    | succ k ih =>
      have e1 : m * Int.ofNat (2 ^ (k + 1)) = m * Int.ofNat (2 ^ k) * 2 := by
        rw [Nat.pow_succ, Int.mul_assoc]; rfl
      rw [e1, cast_mul, Nat.succ_add]
      simp only [power]
      rw [rmul_assoc, ← rmul_assoc (Reals.cast 2), two_half, rone_mul, ih]
  unfold scaleUp
  split
  · rename_i h; subst h; rw [Nat.zero_add]
  · exact key k

theorem val_plus (a b : Dyad) : (val (plus a b) : R) = val a + val b := by
  unfold plus
  split
  · rename_i h
    have := val_scaleUp (R := R) a.m (b.e - a.e) a.e
    rw [Nat.sub_add_cancel h] at this
    simp only [val, cast_add, radd_mul, this]
  · rename_i h
    have := val_scaleUp (R := R) b.m (a.e - b.e) b.e
    rw [Nat.sub_add_cancel (by omega)] at this
    simp only [val, cast_add, radd_mul, this]

theorem cast_zero : (Reals.cast 0 : R) = 0 := Reals.cast_zero

theorem val_minus (a : Dyad) : (val (minus a) : R) = -val a := by
  apply eq_neg_of_add_eq_zero
  simp only [val, minus]
  rw [← radd_mul, ← cast_add, Int.add_right_neg, cast_zero, rzero_mul]

theorem val_nonneg {a : Dyad} (h : 0 ≤ a.m) : (0 : R) ≤ val a := by
  have := mul_le (R := R) (Reals.cast_nonneg a.m h) (power_nonneg a.e)
  have e : (Reals.cast a.m : R) * 0 = 0 := rmul_zero _
  rw [e] at this
  exact this

theorem atMost_sound {a b : Dyad} (h : atMost a b = true) : (val a : R) ≤ val b := by
  have h' : 0 ≤ (plus b (minus a)).m := by simp [atMost, less0] at h; omega
  have := add_le (val_nonneg (R := R) h') (le_refl (val a))
  rwa [val_plus, val_minus, rzero_add, radd_assoc, rneg_add_self, radd_zero] at this

theorem compose_correct : ∀ (ps : List (Dyad × Dyad)) (s t : Dyad) (y : R),
    after ps (y * val s + val t) = y * val (compose ps s t).1 + val (compose ps s t).2 := by
  intro ps
  induction ps with
  | nil => intro s t y; rfl
  | cons p ps ih =>
    intro s t y
    obtain ⟨s', t'⟩ := p
    simp only [after, compose]
    rw [← ih, val_times, val_plus, val_times, radd_mul, rmul_assoc, radd_assoc]

theorem after_eq (ps : List (Dyad × Dyad)) (y : R) :
    after ps y = y * val (compose ps one zero).1 + val (compose ps one zero).2 := by
  rw [← compose_correct]
  have h1 : (val one : R) = 1 := by
    have : (Reals.cast 1 : R) = 1 := by
      have h := two_half (R := R)
      have h2 : (Reals.cast 2 : R) = Reals.cast 1 * Reals.cast 2 := by rw [← cast_mul]; rfl
      have h3 : (Reals.cast 1 : R) * (Reals.cast 2 * Reals.half) = 1 := by rw [← rmul_assoc, ← h2, h]
      rwa [h, rmul_one] at h3
    simp only [val, one, power, this, rmul_one]
  have h0 : (val zero : R) = 0 := by simp only [val, zero, cast_zero, rzero_mul]
  rw [h1, h0, rmul_one, radd_zero]

/-- The difference of one pair of weights. -/
def gap (s s' : Dyad) (w : Dyad × Dyad) : Dyad := plus (times s w.1) (minus (times s' w.2))

def gaps (s s' : Dyad) : List (Dyad × Dyad) → List R → R
  | w :: ws, x :: xs => val (gap s s' w) * x + gaps s s' ws xs
  | _, _ => 0

theorem gaps_eq (s s' : Dyad) : ∀ (ws : List (Dyad × Dyad)) (xs : List R),
    gaps s s' ws xs = weighted Prod.fst ws xs * val s + -(weighted Prod.snd ws xs * val s') := by
  intro ws
  induction ws with
  | nil => intro xs; simp only [gaps, weighted, rzero_mul, radd_neg]
  | cons w ws ih =>
    intro xs
    cases xs with
    | nil => simp only [gaps, weighted, rzero_mul, radd_neg]
    | cons x xs =>
      have neg_add : ∀ a b : R, -(a + b) = -a + -b := by
        intro a b
        apply Eq.symm
        apply eq_neg_of_add_eq_zero
        rw [radd_add_add_comm, radd_neg, radd_neg, radd_zero]
      simp only [gaps, weighted, gap, ih, val_plus, val_minus, val_times, radd_mul, neg_add]
      rw [rneg_mul, rmul_assoc, rmul_assoc, rmul_comm (val s), rmul_comm (val s'),
        radd_add_add_comm]

theorem spread_sound (s s' lo hi : Dyad) : ∀ (ws : List (Dyad × Dyad)) (xs : List R) (l u : Dyad) (y : R),
    xs.length = ws.length → (∀ x ∈ xs, val lo ≤ x ∧ x ≤ val hi) → val l ≤ y → y ≤ val u →
      val (spread s s' lo hi ws l u).1 ≤ y + gaps s s' ws xs ∧
        y + gaps s s' ws xs ≤ val (spread s s' lo hi ws l u).2 := by
  intro ws
  induction ws with
  | nil =>
    intro xs l u y _ _ hl hu
    simp only [spread, gaps, radd_zero]
    exact ⟨hl, hu⟩
  | cons w ws ih =>
    intro xs l u y hn hb hl hu
    cases xs with
    | nil => simp at hn
    | cons x xs =>
      obtain ⟨w1, w2⟩ := w
      have hx := hb x (List.mem_cons_self _ _)
      have hb' : ∀ x ∈ xs, val lo ≤ x ∧ x ≤ val hi := fun z hz => hb z (List.mem_cons_of_mem _ hz)
      have hn' : xs.length = ws.length := by simpa using hn
      simp only [spread, gaps]
      rw [← radd_assoc]
      have hg : gap s s' (w1, w2) = plus (times s w1) (minus (times s' w2)) := rfl
      rw [← hg]
      generalize gap s s' (w1, w2) = d
      split
      · rename_i h0
        have e : (val d : R) * x = 0 := by simp only [val, h0, cast_zero, rzero_mul]
        rw [e, radd_zero]
        exact ih xs l u y hn' hb' hl hu
      · split
        · rename_i h
          have hd : 0 ≤ (minus d).m := by simp [less0] at h; simp only [minus]; omega
          have hd := val_nonneg (R := R) hd
          rw [val_minus] at hd
          have flip : ∀ {a b : R}, a ≤ b → val d * b ≤ val d * a := by
            intro a b hab
            have := neg_le (mul_le hd hab)
            have nn : ∀ a : R, - -a = a := fun a => (eq_neg_of_add_eq_zero (rneg_add_self a)).symm
            rwa [rneg_mul, rneg_mul, nn, nn] at this
          exact ih xs _ _ _ hn' hb' (by rw [val_plus, val_times]; exact add_le hl (flip hx.2))
            (by rw [val_plus, val_times]; exact add_le hu (flip hx.1))
        · rename_i h
          have hd : 0 ≤ d.m := by simp [less0] at h; omega
          have hd := val_nonneg (R := R) hd
          exact ih xs _ _ _ hn' hb' (by rw [val_plus, val_times]; exact add_le hl (mul_le hd hx.1))
            (by rw [val_plus, val_times]; exact add_le hu (mul_le hd hx.2))

theorem equalWeights_sound (s s' : Dyad) : ∀ (ws : List (Dyad × Dyad)) (xs : List R),
    equalWeights s s' ws = true → gaps s s' ws xs = 0 := by
  intro ws
  induction ws with
  | nil => intro xs _; rfl
  | cons w ws ih =>
    intro xs h
    cases xs with
    | nil => rfl
    | cons x xs =>
      simp only [equalWeights] at h
      split at h
      · rename_i h0
        have e : (val (gap s s' w) : R) = 0 := by
          have : (gap s s' w).m = 0 := h0
          simp only [val, this, cast_zero, rzero_mul]
        simp only [gaps, ih xs h, e, rzero_mul, radd_zero]
      · cases h

/-- Within `tol` on both sides, for every input in the box, or for every input. -/
theorem near_correct (tol : Dyad) (box : Option (Dyad × Dyad)) (p : Pair) (h : near tol box p = true) (xs : List R)
    (hn : xs.length = p.weights.length)
    (hb : ∀ lo hi, box = some (lo, hi) → ∀ x ∈ xs, val lo ≤ x ∧ x ≤ val hi) :
    -val tol ≤ output p xs + -output' p xs ∧ output p xs + -output' p xs ≤ val tol := by
  have neg_add : ∀ a b : R, -(a + b) = -a + -b := by
    intro a b
    apply Eq.symm
    apply eq_neg_of_add_eq_zero
    rw [radd_add_add_comm, radd_neg, radd_neg, radd_zero]
  have inside_sound : ∀ (r : Dyad × Dyad) (y : R), inside tol r = true → val r.1 ≤ y → y ≤ val r.2 →
      -val tol ≤ y ∧ y ≤ val tol := by
    intro r y hr h1 h2
    unfold inside at hr
    split at hr
    · rename_i hr1
      have := atMost_sound (R := R) hr1
      rw [val_minus] at this
      exact ⟨le_trans this h1, le_trans h2 (atMost_sound hr)⟩
    · cases hr
  unfold near at h
  simp only [output, output', after_eq p.post, after_eq p.post']
  generalize compose p.post one zero = f at *
  generalize compose p.post' one zero = g at *
  have e : (weighted Prod.fst p.weights xs + val p.bias) * val f.1 + val f.2 +
      -((weighted Prod.snd p.weights xs + val p.bias') * val g.1 + val g.2) =
      val (plus (plus (times p.bias f.1) f.2) (minus (plus (times p.bias' g.1) g.2))) + gaps f.1 g.1 p.weights xs := by
    rw [gaps_eq]
    simp only [val_plus, val_minus, val_times, radd_mul, neg_add]
    simp only [radd_assoc, radd_left_comm, radd_comm]
  rw [e]
  simp only at h
  generalize plus (plus (times p.bias f.1) f.2) (minus (plus (times p.bias' g.1) g.2)) = c at *
  cases box with
  | some b =>
    obtain ⟨lo, hi⟩ := b
    have := spread_sound f.1 g.1 lo hi p.weights xs c c (val c) hn (hb lo hi rfl) (le_refl _) (le_refl _)
    exact inside_sound _ _ h this.1 this.2
  | none =>
    simp only at h
    split at h
    · rename_i he
      rw [equalWeights_sound _ _ _ _ he, radd_zero]
      exact inside_sound _ _ h (le_refl _) (le_refl _)
    · cases h

end

end Nfcxx.Arith.Affine
