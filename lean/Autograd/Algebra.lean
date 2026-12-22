/-!
Algebra for the autograd proofs: a commutative ring given by its axioms, finite sums, and the inner product of two
tensors over a shape.

The toolchain has no Mathlib, so the ring is a small class of its own and the few identities the proofs need are
derived here from the axioms. Every theorem holds in any commutative ring, the reals included.
-/

namespace Nfcxx.Autograd

/-- A commutative ring with one, by its axioms. -/
class CRing (R : Type) where
  zero : R
  one : R
  add : R → R → R
  mul : R → R → R
  neg : R → R
  add_assoc : ∀ a b c : R, add (add a b) c = add a (add b c)
  add_comm : ∀ a b : R, add a b = add b a
  add_zero : ∀ a : R, add a zero = a
  add_neg : ∀ a : R, add a (neg a) = zero
  mul_assoc : ∀ a b c : R, mul (mul a b) c = mul a (mul b c)
  mul_comm : ∀ a b : R, mul a b = mul b a
  mul_one : ∀ a : R, mul a one = a
  mul_add : ∀ a b c : R, mul a (add b c) = add (mul a b) (mul a c)

variable {R : Type} [CRing R]

scoped instance : Add R := ⟨CRing.add⟩
scoped instance : Mul R := ⟨CRing.mul⟩
scoped instance : Neg R := ⟨CRing.neg⟩
scoped instance : OfNat R 0 := ⟨CRing.zero⟩
scoped instance : OfNat R 1 := ⟨CRing.one⟩

theorem radd_assoc (a b c : R) : a + b + c = a + (b + c) := CRing.add_assoc a b c
theorem radd_comm (a b : R) : a + b = b + a := CRing.add_comm a b
theorem radd_zero (a : R) : a + 0 = a := CRing.add_zero a
theorem radd_neg (a : R) : a + -a = 0 := CRing.add_neg a
theorem rmul_assoc (a b c : R) : a * b * c = a * (b * c) := CRing.mul_assoc a b c
theorem rmul_comm (a b : R) : a * b = b * a := CRing.mul_comm a b
theorem rmul_one (a : R) : a * 1 = a := CRing.mul_one a
theorem rmul_add (a b c : R) : a * (b + c) = a * b + a * c := CRing.mul_add a b c

theorem rzero_add (a : R) : 0 + a = a := by rw [radd_comm, radd_zero]

theorem radd_mul (a b c : R) : (a + b) * c = a * c + b * c := by
  rw [rmul_comm, rmul_add, rmul_comm c a, rmul_comm c b]

theorem radd_left_comm (a b c : R) : a + (b + c) = b + (a + c) := by
  rw [← radd_assoc, radd_comm a b, radd_assoc]

theorem radd_add_add_comm (a b c d : R) : (a + b) + (c + d) = (a + c) + (b + d) := by
  rw [radd_assoc, radd_assoc, radd_left_comm b c d]

theorem radd_right_comm (a b c : R) : a + b + c = a + c + b := by
  rw [radd_assoc, radd_comm b c, ← radd_assoc]

theorem rneg_add_self (a : R) : -a + a = 0 := by rw [radd_comm, radd_neg]

/-- `a + b = a` leaves `b = 0`. -/
theorem radd_cancel {a b : R} (h : a + b = a) : b = 0 :=
  calc b = 0 + b := (rzero_add b).symm
    _ = (-a + a) + b := by rw [rneg_add_self]
    _ = -a + (a + b) := radd_assoc _ _ _
    _ = -a + a := by rw [h]
    _ = 0 := rneg_add_self a

theorem rmul_zero (a : R) : a * 0 = 0 := by
  apply radd_cancel (a := a * 0)
  rw [← rmul_add, radd_zero]

theorem rzero_mul (a : R) : 0 * a = 0 := by rw [rmul_comm, rmul_zero]

/-- The additive inverse is unique. -/
theorem eq_neg_of_add_eq_zero {x y : R} (h : x + y = 0) : y = -x :=
  calc y = 0 + y := (rzero_add y).symm
    _ = (-x + x) + y := by rw [rneg_add_self]
    _ = -x + (x + y) := radd_assoc _ _ _
    _ = -x + 0 := by rw [h]
    _ = -x := radd_zero _

theorem rmul_neg (a b : R) : a * -b = -(a * b) := by
  apply eq_neg_of_add_eq_zero
  rw [← rmul_add, radd_neg, rmul_zero]

theorem rneg_mul (a b : R) : -a * b = -(a * b) := by
  rw [rmul_comm, rmul_neg, rmul_comm]

/-! ## Finite sums -/

/-- `sum n f` is `f 0 + ... + f (n - 1)`. -/
def sum : Nat → (Nat → R) → R
  | 0, _ => 0
  | n + 1, f => sum n f + f n

theorem sum_congr {n : Nat} {f g : Nat → R} (h : ∀ i, i < n → f i = g i) : sum n f = sum n g := by
  induction n with
  | zero => rfl
  | succ n ih =>
    simp only [sum]
    rw [ih (fun i hi => h i (Nat.lt_succ_of_lt hi)), h n (Nat.lt_succ_self n)]

theorem sum_zero (n : Nat) : sum n (fun _ => (0 : R)) = 0 := by
  induction n with
  | zero => rfl
  | succ n ih => simp only [sum]; rw [ih, radd_zero]

theorem sum_add (n : Nat) (f g : Nat → R) : sum n (fun i => f i + g i) = sum n f + sum n g := by
  induction n with
  | zero => simp only [sum]; rw [radd_zero]
  | succ n ih => simp only [sum]; rw [ih, radd_add_add_comm]

theorem mul_sum (a : R) (n : Nat) (f : Nat → R) : a * sum n f = sum n (fun i => a * f i) := by
  induction n with
  | zero => simp only [sum]; rw [rmul_zero]
  | succ n ih => simp only [sum]; rw [rmul_add, ih]

theorem sum_mul (a : R) (n : Nat) (f : Nat → R) : sum n f * a = sum n (fun i => f i * a) := by
  induction n with
  | zero => simp only [sum]; rw [rzero_mul]
  | succ n ih => simp only [sum]; rw [radd_mul, ih]

/-- Two nested sums commute. -/
theorem sum_swap (m n : Nat) (f : Nat → Nat → R) :
    sum m (fun i => sum n (fun j => f i j)) = sum n (fun j => sum m (fun i => f i j)) := by
  induction m with
  | zero => simp only [sum]; rw [sum_zero]
  | succ m ih => simp only [sum]; rw [sum_add, ih]

/-- Changing one term of a sum by `c` changes the sum by `c`. -/
theorem sum_update {n a : Nat} (ha : a < n) {f g : Nat → R} {c : R}
    (hne : ∀ j, j ≠ a → g j = f j) (heq : g a = f a + c) : sum n g = sum n f + c := by
  induction n with
  | zero => exact absurd ha (Nat.not_lt_zero a)
  | succ n ih =>
    simp only [sum]
    cases Nat.lt_or_ge a n with
    | inl hlt =>
      rw [ih hlt, hne n (Nat.ne_of_gt hlt), radd_right_comm]
    | inr hge =>
      have han : a = n := Nat.le_antisymm (Nat.le_of_lt_succ ha) hge
      subst han
      rw [sum_congr (f := g) (g := f) (fun j hj => hne j (Nat.ne_of_lt hj)), heq, radd_assoc]

/-! ## Tensors as functions of a multi-index -/

abbrev Shape := List Nat
abbrev Idx := List Nat

/-- A tensor is a total function of its multi-index. Its shape is kept beside it; only in-shape indices matter. -/
abbrev T (R : Type) := Idx → R

/-- The sum of `f` over every index of the shape. -/
def sumOver : Shape → (Idx → R) → R
  | [], f => f []
  | d :: ds, f => sum d (fun i => sumOver ds (fun ix => f (i :: ix)))

theorem sumOver_add (s : Shape) (f g : Idx → R) :
    sumOver s (fun ix => f ix + g ix) = sumOver s f + sumOver s g := by
  induction s generalizing f g with
  | nil => rfl
  | cons d ds ih =>
    simp only [sumOver]
    rw [← sum_add]
    apply sum_congr
    intro i _
    exact ih _ _

theorem sumOver_zero (s : Shape) : sumOver s (fun _ => (0 : R)) = 0 := by
  induction s with
  | nil => rfl
  | cons d ds ih => simp only [sumOver]; rw [ih, sum_zero]

/-- The inner product of two tensors over a shape. -/
def dot (s : Shape) (a b : T R) : R := sumOver s (fun ix => a ix * b ix)

def tzero : T R := fun _ => 0
def tones : T R := fun _ => 1
def tadd (a b : T R) : T R := fun ix => a ix + b ix
def tneg (a : T R) : T R := fun ix => -a ix
def tmul (a b : T R) : T R := fun ix => a ix * b ix
def tmap (f : R → R) (a : T R) : T R := fun ix => f (a ix)

/-- The matrix product of two rank-2 tensors with inner dimension `k`. -/
def tmatmul (k : Nat) (a b : T R) : T R := fun ix =>
  match ix with
  | [i, j] => sum k (fun l => a [i, l] * b [l, j])
  | _ => 0

/-- The transpose of a rank-2 tensor. -/
def ttranspose (a : T R) : T R := fun ix =>
  match ix with
  | [i, j] => a [j, i]
  | _ => 0

theorem dot_congr (s : Shape) {a b a' b' : T R} (h : ∀ ix, a ix * b ix = a' ix * b' ix) :
    dot s a b = dot s a' b' := by
  have : (fun ix => a ix * b ix) = (fun ix => a' ix * b' ix) := funext h
  simp only [dot, this]

theorem dot_add_right (s : Shape) (g x y : T R) : dot s g (tadd x y) = dot s g x + dot s g y := by
  simp only [dot, tadd]
  rw [← sumOver_add]
  congr 1
  funext ix
  exact rmul_add _ _ _

theorem dot_add_left (s : Shape) (x y d : T R) : dot s (tadd x y) d = dot s x d + dot s y d := by
  simp only [dot, tadd]
  rw [← sumOver_add]
  congr 1
  funext ix
  exact radd_mul _ _ _

theorem dot_zero_left (s : Shape) (d : T R) : dot s tzero d = 0 := by
  have h : (fun ix => (0 : R) * d ix) = (fun _ => (0 : R)) := funext (fun ix => rzero_mul _)
  simp only [dot, tzero, h]
  exact sumOver_zero s

theorem dot_zero_right (s : Shape) (g : T R) : dot s g tzero = 0 := by
  have h : (fun ix => g ix * (0 : R)) = (fun _ => (0 : R)) := funext (fun ix => rmul_zero _)
  simp only [dot, tzero, h]
  exact sumOver_zero s

theorem dot_neg (s : Shape) (g x : T R) : dot s g (tneg x) = dot s (tneg g) x :=
  dot_congr s (fun ix => by simp only [tneg]; rw [rmul_neg, rneg_mul])

/-- `g * (x * b) = (g * b) * x`: the adjoint of multiplying on the right by `b`. -/
theorem dot_mul_right (s : Shape) (g x b : T R) : dot s g (tmul x b) = dot s (tmul g b) x :=
  dot_congr s (fun ix => by simp only [tmul]; rw [rmul_comm (x ix) (b ix), rmul_assoc])

/-- `g * (a * x) = (g * a) * x`: the adjoint of multiplying on the left by `a`. -/
theorem dot_mul_left (s : Shape) (g a x : T R) : dot s g (tmul a x) = dot s (tmul g a) x :=
  dot_congr s (fun ix => by simp only [tmul]; rw [rmul_assoc])

/-- The adjoint of `X ↦ X · B` is `G ↦ G · Bᵀ`. -/
theorem dot_matmul_left (m k n : Nat) (g x b : T R) :
    dot [m, n] g (tmatmul k x b) = dot [m, k] (tmatmul n g (ttranspose b)) x := by
  simp only [dot, sumOver, tmatmul, ttranspose]
  apply sum_congr
  intro i _
  have h1 : (fun j => g [i, j] * sum k (fun l => x [i, l] * b [l, j]))
      = (fun j => sum k (fun l => g [i, j] * (x [i, l] * b [l, j]))) := by
    funext j; rw [mul_sum]
  have h2 : (fun l => sum n (fun j => g [i, j] * b [l, j]) * x [i, l])
      = (fun l => sum n (fun j => g [i, j] * (x [i, l] * b [l, j]))) := by
    funext l
    rw [sum_mul]
    apply sum_congr
    intro j _
    rw [rmul_comm (x [i, l]) (b [l, j]), rmul_assoc]
  rw [h1, h2, sum_swap]

/-- The adjoint of `X ↦ A · X` is `G ↦ Aᵀ · G`. -/
theorem dot_matmul_right (m k n : Nat) (g a x : T R) :
    dot [m, n] g (tmatmul k a x) = dot [k, n] (tmatmul m (ttranspose a) g) x := by
  simp only [dot, sumOver, tmatmul, ttranspose]
  -- Both sides become a sum over l, j and i of `g[i,j] * (a[i,l] * x[l,j])`.
  have hl : sum m (fun i => sum n (fun j => g [i, j] * sum k (fun l => a [i, l] * x [l, j])))
      = sum k (fun l => sum n (fun j => sum m (fun i => g [i, j] * (a [i, l] * x [l, j])))) := by
    have e1 : (fun i => sum n (fun j => g [i, j] * sum k (fun l => a [i, l] * x [l, j])))
        = (fun i => sum k (fun l => sum n (fun j => g [i, j] * (a [i, l] * x [l, j])))) := by
      funext i
      rw [← sum_swap]
      apply sum_congr
      intro j _
      rw [mul_sum]
    rw [e1, sum_swap]
    apply sum_congr
    intro l _
    rw [sum_swap]
  have hr : sum k (fun l => sum n (fun j => sum m (fun i => a [i, l] * g [i, j]) * x [l, j]))
      = sum k (fun l => sum n (fun j => sum m (fun i => g [i, j] * (a [i, l] * x [l, j])))) := by
    apply sum_congr
    intro l _
    apply sum_congr
    intro j _
    rw [sum_mul]
    apply sum_congr
    intro i _
    rw [rmul_comm (a [i, l]) (g [i, j]), rmul_assoc]
  rw [hl, hr]

/-- The transpose is its own adjoint. -/
theorem dot_transpose (m n : Nat) (g x : T R) :
    dot [n, m] g (ttranspose x) = dot [m, n] (ttranspose g) x := by
  simp only [dot, sumOver, ttranspose]
  rw [sum_swap]

end Nfcxx.Autograd
