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

theorem rmul_left_comm (a b c : R) : a * (b * c) = b * (a * c) := by
  rw [← rmul_assoc, rmul_comm a b, rmul_assoc]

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

/-- The quotient rule's adjoint: `g * ((da + -(y * db)) * r) = (g * r) * da + -((g * r) * y) * db`. -/
theorem dot_div (s : Shape) (g da db y r : T R) :
    dot s g (tmul (tadd da (tneg (tmul y db))) r)
      = dot s (tmul g r) da + dot s (tneg (tmul (tmul g r) y)) db := by
  have e1 : dot s g (tmul (tadd da (tneg (tmul y db))) r)
      = dot s g (tadd (tmul da r) (tmul (tneg (tmul y db)) r)) :=
    dot_congr s (fun ix => by simp only [tmul, tadd, tneg]; rw [radd_mul])
  have e3 : dot s g (tmul (tneg (tmul y db)) r) = dot s (tneg (tmul (tmul g r) y)) db :=
    dot_congr s (fun ix => by
      simp only [tmul, tneg]
      rw [rneg_mul, rmul_neg, rneg_mul]
      congr 1
      rw [rmul_comm (y ix * db ix) (r ix), ← rmul_assoc, ← rmul_assoc])
  rw [e1, dot_add_right, dot_mul_right, e3]

/-- `g * (-(y * y) * d) = -(g * (y * y)) * d`. -/
theorem dot_recip (s : Shape) (g y d : T R) :
    dot s g (tmul (tneg (tmul y y)) d) = dot s (tneg (tmul g (tmul y y))) d :=
  dot_congr s (fun ix => by simp only [tmul, tneg]; rw [rneg_mul, rmul_neg, rneg_mul, ← rmul_assoc])

/-- `g * ((1 - y²) * d) = (g - g * y²) * d`: the adjoint of tanh's tangent, without a tensor of ones. -/
theorem dot_tanh (s : Shape) (g y d : T R) :
    dot s g (tmul (tadd tones (tneg (tmul y y))) d) = dot s (tadd g (tneg (tmul g (tmul y y)))) d :=
  dot_congr s (fun ix => by
    simp only [tmul, tadd, tneg, tones]
    rw [← rmul_assoc, rmul_add, rmul_one, rmul_neg])

/-- `g * ((y * (1 - y)) * d) = (g * y - (g * y) * y) * d`: the adjoint of sigmoid's tangent. -/
theorem dot_sigmoid (s : Shape) (g y d : T R) :
    dot s g (tmul (tmul y (tadd tones (tneg y))) d)
      = dot s (tadd (tmul g y) (tneg (tmul (tmul g y) y))) d :=
  dot_congr s (fun ix => by
    simp only [tmul, tadd, tneg, tones]
    rw [← rmul_assoc, ← rmul_assoc, rmul_add, rmul_one, rmul_neg])

/-- Every entry times the scalar `c`. -/
def tscale (c : R) (a : T R) : T R := fun ix => c * a ix

theorem dot_scale (s : Shape) (c : R) (g x : T R) : dot s g (tscale c x) = dot s (tscale c g) x :=
  dot_congr s (fun ix => by simp only [tscale]; rw [rmul_left_comm, rmul_assoc])

/-- `g * ((1 - e) * d) = (g - g * e) * d`. -/
theorem dot_one_minus (s : Shape) (g e d : T R) :
    dot s g (tmul (tadd tones (tneg e)) d) = dot s (tadd g (tneg (tmul g e))) d :=
  dot_congr s (fun ix => by
    simp only [tmul, tadd, tneg, tones]
    rw [← rmul_assoc, rmul_add, rmul_one, rmul_neg])

theorem dot_comm (s : Shape) (a b : T R) : dot s a b = dot s b a :=
  dot_congr s (fun ix => rmul_comm _ _)

theorem sum_one (f : Nat → R) : sum 1 f = f 0 := by
  show (0 : R) + f 0 = f 0
  exact rzero_add _

/-- A sum over a shape and a finite sum commute. -/
theorem sumOver_sum_swap (s : Shape) (n : Nat) (F : Nat → Idx → R) :
    sumOver s (fun ix => sum n (fun i => F i ix)) = sum n (fun i => sumOver s (F i)) := by
  induction s generalizing F with
  | nil => rfl
  | cons d ds ih =>
    simp only [sumOver]
    have e : (fun j => sumOver ds (fun ix => sum n (fun i => F i (j :: ix))))
        = (fun j => sum n (fun i => sumOver ds (fun ix => F i (j :: ix)))) := by
      funext j
      exact ih (fun i ix => F i (j :: ix))
    rw [e, sum_swap]

/-! ## Broadcasting and its adjoint

`texpand pre sa a` broadcasts a tensor of shape `sa` to the shape `pre ++ t`, the way ONNX and numpy do: the leading
axes `pre` are new, and an axis of `sa` of size 1 is repeated along the matching axis of `t`. `tsumTo pre sa t g` goes
the other way: it sums a tensor of shape `pre ++ t` over the new axes and over the repeated ones. Each is the adjoint
of the other (`dot_expand`, `dot_sumTo`).
-/

/-- Whether a shape `sa` broadcasts to a shape `t` of the same rank: each axis is equal or has size 1. -/
def bokA : Shape → Shape → Bool
  | [], [] => true
  | d :: ds, e :: es => (decide (d = e) || decide (d = 1)) && bokA ds es
  | _, _ => false

/-- The index of the source that index `ix` of the broadcast reads (same rank). -/
def bproj : Shape → Idx → Idx
  | d :: ds, i :: ix => (if d = 1 then 0 else i) :: bproj ds ix
  | _, _ => []

def texpandA (sa : Shape) (a : T R) : T R := fun ix => a (bproj sa ix)

/-- Sum a tensor of shape `t` down to the shape `sa` of the same rank: over each axis where `sa` has size 1. -/
def tredA : Shape → Shape → T R → T R
  | d :: ds, e :: es, g => fun jx =>
    match jx with
    | j :: jx' =>
      if d = 1 then sum e (fun i => tredA ds es (fun ix => g (i :: ix)) jx')
      else tredA ds es (fun ix => g (j :: ix)) jx'
    | [] => 0
  | _, _, g => fun _ => g []

def texpand (pre sa : Shape) (a : T R) : T R := fun ix => texpandA sa a (ix.drop pre.length)

def tsumTo (pre sa t : Shape) (g : T R) : T R :=
  tredA sa t (fun jx => sumOver pre (fun px => g (px ++ jx)))

theorem dot_expandA (sa t : Shape) (h : bokA sa t = true) (g x : T R) :
    dot t g (texpandA sa x) = dot sa (tredA sa t g) x := by
  induction sa generalizing t g x with
  | nil =>
    cases t with
    | nil => rfl
    | cons e es => simp [bokA] at h
  | cons d ds ih =>
    cases t with
    | nil => simp [bokA] at h
    | cons e es =>
      simp only [bokA, Bool.and_eq_true, Bool.or_eq_true, decide_eq_true_eq] at h
      obtain ⟨hde, hrest⟩ := h
      by_cases hd : d = 1
      · -- The axis is repeated: the adjoint sums over it.
        have hl : dot (e :: es) g (texpandA (d :: ds) x)
            = sum e (fun i => dot es (fun ix => g (i :: ix)) (texpandA ds (fun jx => x (0 :: jx)))) := by
          simp only [dot, sumOver, texpandA, bproj, if_pos hd]
        have hr : dot (d :: ds) (tredA (d :: ds) (e :: es) g) x
            = sum e (fun i => dot ds (tredA ds es (fun ix => g (i :: ix))) (fun jx => x (0 :: jx))) := by
          subst hd
          simp only [dot, sumOver, tredA, if_true]
          rw [sum_one, ← sumOver_sum_swap]
          congr 1
          funext jx
          rw [sum_mul]
        rw [hl, hr]
        apply sum_congr
        intro i _
        exact ih es hrest _ _
      · -- The axis is kept: `d = e`.
        have hde' : d = e := by
          cases hde with
          | inl h1 => exact h1
          | inr h1 => exact absurd h1 hd
        subst hde'
        have hl : dot (d :: es) g (texpandA (d :: ds) x)
            = sum d (fun i => dot es (fun ix => g (i :: ix)) (texpandA ds (fun jx => x (i :: jx)))) := by
          simp only [dot, sumOver, texpandA, bproj, if_neg hd]
        have hr : dot (d :: ds) (tredA (d :: ds) (d :: es) g) x
            = sum d (fun i => dot ds (tredA ds es (fun ix => g (i :: ix))) (fun jx => x (i :: jx))) := by
          simp only [dot, sumOver, tredA, if_neg hd]
        rw [hl, hr]
        apply sum_congr
        intro i _
        exact ih es hrest _ _

/-- A tensor that ignores the leading axes `pre` pairs with the sum over them. -/
theorem dot_prefix (pre t : Shape) (g y : T R) :
    dot (pre ++ t) g (fun ix => y (ix.drop pre.length))
      = dot t (fun jx => sumOver pre (fun px => g (px ++ jx))) y := by
  induction pre generalizing g with
  | nil => rfl
  | cons p ps ih =>
    have hl : dot ((p :: ps) ++ t) g (fun ix => y (ix.drop (p :: ps).length))
        = sum p (fun i => dot (ps ++ t) (fun ix => g (i :: ix)) (fun ix => y (ix.drop ps.length))) := by
      simp only [dot, List.cons_append, sumOver, List.length_cons, List.drop_succ_cons]
      rfl
    have hr : dot t (fun jx => sumOver (p :: ps) (fun px => g (px ++ jx))) y
        = sum p (fun i => dot t (fun jx => sumOver ps (fun px => g (i :: (px ++ jx)))) y) := by
      simp only [dot, sumOver, List.cons_append]
      rw [← sumOver_sum_swap]
      congr 1
      funext jx
      rw [sum_mul]
    rw [hl, hr]
    apply sum_congr
    intro i _
    exact ih _

/-- The adjoint of broadcasting is summing over the broadcast axes. -/
theorem dot_expand (pre sa t : Shape) (h : bokA sa t = true) (g x : T R) :
    dot (pre ++ t) g (texpand pre sa x) = dot sa (tsumTo pre sa t g) x := by
  unfold texpand tsumTo
  rw [dot_prefix pre t g (texpandA sa x), dot_expandA sa t h]

/-- The adjoint of summing over the broadcast axes is broadcasting. -/
theorem dot_sumTo (pre sa t : Shape) (h : bokA sa t = true) (g x : T R) :
    dot sa g (tsumTo pre sa t x) = dot (pre ++ t) (texpand pre sa g) x := by
  rw [dot_comm, ← dot_expand pre sa t h, dot_comm]

/-! ## Negation through sums -/

theorem rneg_add (a b : R) : -(a + b) = -a + -b := by
  apply Eq.symm
  apply eq_neg_of_add_eq_zero
  rw [radd_add_add_comm, radd_neg, radd_neg, radd_zero]

theorem rneg_zero : -(0 : R) = 0 := by
  apply Eq.symm
  apply eq_neg_of_add_eq_zero
  exact radd_zero _

theorem sum_neg (n : Nat) (f : Nat → R) : sum n (fun i => -f i) = -sum n f := by
  induction n with
  | zero => simp only [sum]; exact rneg_zero.symm
  | succ n ih => simp only [sum]; rw [ih, rneg_add]

theorem sumOver_neg (s : Shape) (f : Idx → R) : sumOver s (fun ix => -f ix) = -sumOver s f := by
  induction s generalizing f with
  | nil => rfl
  | cons d ds ih =>
    simp only [sumOver]
    rw [← sum_neg]
    apply sum_congr
    intro i _
    exact ih _

/-- `⟨g, -x⟩ = -⟨g, x⟩`. -/
theorem dot_neg_right (s : Shape) (g x : T R) : dot s g (tneg x) = -dot s g x := by
  simp only [dot, tneg]
  rw [← sumOver_neg]
  congr 1
  funext ix
  exact rmul_neg _ _

theorem dot_neg_left (s : Shape) (g x : T R) : dot s (tneg g) x = -dot s g x := by
  rw [dot_comm, dot_neg_right, dot_comm]

/-! ## Axes of size 1: squeeze and unsqueeze

A mask over the axes of the larger shape says which ones are removed (`true`); each of those has size 1.
-/

/-- The index of the larger tensor for an index of the smaller one: 0 at each removed axis. -/
def sqIdx : List Bool → Idx → Idx
  | true :: m, jx => 0 :: sqIdx m jx
  | false :: m, j :: jx => j :: sqIdx m jx
  | _, _ => []

/-- The index of the smaller tensor for an index of the larger one: the removed axes dropped. -/
def unsqIdx : List Bool → Idx → Idx
  | true :: m, _ :: ix => unsqIdx m ix
  | false :: m, i :: ix => i :: unsqIdx m ix
  | _, _ => []

def tsqueeze (m : List Bool) (a : T R) : T R := fun jx => a (sqIdx m jx)
def tunsqueeze (m : List Bool) (a : T R) : T R := fun ix => a (unsqIdx m ix)

/-- The shape left when the masked axes of `L` are removed; `none` unless each of them has size 1. -/
def sqShape : List Bool → Shape → Option Shape
  | [], [] => some []
  | true :: m, d :: ds => if d = 1 then sqShape m ds else none
  | false :: m, d :: ds =>
    match sqShape m ds with
    | some r => some (d :: r)
    | none => none
  | _, _ => none

theorem dot_squeeze (m : List Bool) (L S : Shape) (h : sqShape m L = some S) (g x : T R) :
    dot S g (tsqueeze m x) = dot L (tunsqueeze m g) x := by
  induction m generalizing L S g x with
  | nil =>
    cases L with
    | nil => simp only [sqShape, Option.some.injEq] at h; subst h; rfl
    | cons d ds => simp [sqShape] at h
  | cons bit m ih =>
    cases L with
    | nil => cases bit <;> simp [sqShape] at h
    | cons d ds =>
      cases bit with
      | true =>
        simp only [sqShape] at h
        by_cases hd : d = 1
        · rw [if_pos hd] at h
          subst hd
          have hr : dot (1 :: ds) (tunsqueeze (true :: m) g) x
              = dot ds (tunsqueeze m g) (fun ix => x (0 :: ix)) := by
            simp only [dot, sumOver, tunsqueeze, unsqIdx]
            rw [sum_one]
          have hl : dot S g (tsqueeze (true :: m) x) = dot S g (tsqueeze m (fun ix => x (0 :: ix))) := by
            simp only [dot, tsqueeze, sqIdx]
          rw [hl, hr]
          exact ih ds S h _ _
        · rw [if_neg hd] at h
          cases h
      | false =>
        simp only [sqShape] at h
        cases hs : sqShape m ds with
        | none => rw [hs] at h; cases h
        | some r =>
          rw [hs] at h
          simp only [Option.some.injEq] at h
          subst h
          have hl : dot (d :: r) g (tsqueeze (false :: m) x)
              = sum d (fun i => dot r (fun jx => g (i :: jx)) (tsqueeze m (fun ix => x (i :: ix)))) := by
            simp only [dot, sumOver, tsqueeze, sqIdx]
          have hr : dot (d :: ds) (tunsqueeze (false :: m) g) x
              = sum d (fun i => dot ds (tunsqueeze m (fun jx => g (i :: jx))) (fun ix => x (i :: ix))) := by
            simp only [dot, sumOver, tunsqueeze, unsqIdx]
          rw [hl, hr]
          apply sum_congr
          intro i _
          exact ih ds r hs _ _

theorem dot_unsqueeze (m : List Bool) (L S : Shape) (h : sqShape m L = some S) (g x : T R) :
    dot L g (tunsqueeze m x) = dot S (tsqueeze m g) x := by
  rw [dot_comm, ← dot_squeeze m L S h, dot_comm]

/-! ## Matrices with leading batch axes -/

/-- Apply `f` to each pair of slices along the leading axes `bs`. -/
def tbatch2 (f : T R → T R → T R) : Shape → T R → T R → T R
  | [], a, b => f a b
  | _ :: ds, a, b => fun ix =>
    match ix with
    | i :: ix' => tbatch2 f ds (fun jx => a (i :: jx)) (fun jx => b (i :: jx)) ix'
    | [] => 0

/-- Apply `f` to each slice along the leading axes `bs`. -/
def tbatch1 (f : T R → T R) : Shape → T R → T R
  | [], a => f a
  | _ :: ds, a => fun ix =>
    match ix with
    | i :: ix' => tbatch1 f ds (fun jx => a (i :: jx)) ix'
    | [] => 0

/-- The matrix product over the last two axes, for each index of the leading axes `bs`. -/
def tbmatmul (bs : Shape) (k : Nat) (a b : T R) : T R := tbatch2 (tmatmul k) bs a b

/-- The transpose of the last two axes. -/
def tbtranspose (bs : Shape) (a : T R) : T R := tbatch1 ttranspose bs a

theorem dot_bmatmul_left (bs : Shape) (m k n : Nat) (g x b : T R) :
    dot (bs ++ [m, n]) g (tbmatmul bs k x b)
      = dot (bs ++ [m, k]) (tbmatmul bs n g (tbtranspose bs b)) x := by
  induction bs generalizing g x b with
  | nil => exact dot_matmul_left m k n g x b
  | cons d ds ih =>
    have hl : dot ((d :: ds) ++ [m, n]) g (tbmatmul (d :: ds) k x b)
        = sum d (fun i => dot (ds ++ [m, n]) (fun jx => g (i :: jx))
            (tbmatmul ds k (fun jx => x (i :: jx)) (fun jx => b (i :: jx)))) := by
      simp only [dot, List.cons_append, sumOver, tbmatmul, tbatch2]
      rfl
    have hr : dot ((d :: ds) ++ [m, k]) (tbmatmul (d :: ds) n g (tbtranspose (d :: ds) b)) x
        = sum d (fun i => dot (ds ++ [m, k])
            (tbmatmul ds n (fun jx => g (i :: jx)) (tbtranspose ds (fun jx => b (i :: jx))))
            (fun jx => x (i :: jx))) := by
      simp only [dot, List.cons_append, sumOver, tbmatmul, tbtranspose, tbatch2, tbatch1]
      rfl
    rw [hl, hr]
    apply sum_congr
    intro i _
    exact ih _ _ _

theorem dot_bmatmul_right (bs : Shape) (m k n : Nat) (g a x : T R) :
    dot (bs ++ [m, n]) g (tbmatmul bs k a x)
      = dot (bs ++ [k, n]) (tbmatmul bs m (tbtranspose bs a) g) x := by
  induction bs generalizing g a x with
  | nil => exact dot_matmul_right m k n g a x
  | cons d ds ih =>
    have hl : dot ((d :: ds) ++ [m, n]) g (tbmatmul (d :: ds) k a x)
        = sum d (fun i => dot (ds ++ [m, n]) (fun jx => g (i :: jx))
            (tbmatmul ds k (fun jx => a (i :: jx)) (fun jx => x (i :: jx)))) := by
      simp only [dot, List.cons_append, sumOver, tbmatmul, tbatch2]
      rfl
    have hr : dot ((d :: ds) ++ [k, n]) (tbmatmul (d :: ds) m (tbtranspose (d :: ds) a) g) x
        = sum d (fun i => dot (ds ++ [k, n])
            (tbmatmul ds m (tbtranspose ds (fun jx => a (i :: jx))) (fun jx => g (i :: jx)))
            (fun jx => x (i :: jx))) := by
      simp only [dot, List.cons_append, sumOver, tbmatmul, tbtranspose, tbatch2, tbatch1]
      rfl
    rw [hl, hr]
    apply sum_congr
    intro i _
    exact ih _ _ _

theorem dot_btranspose (bs : Shape) (m n : Nat) (g x : T R) :
    dot (bs ++ [n, m]) g (tbtranspose bs x) = dot (bs ++ [m, n]) (tbtranspose bs g) x := by
  induction bs generalizing g x with
  | nil => exact dot_transpose m n g x
  | cons d ds ih =>
    have hl : dot ((d :: ds) ++ [n, m]) g (tbtranspose (d :: ds) x)
        = sum d (fun i => dot (ds ++ [n, m]) (fun jx => g (i :: jx)) (tbtranspose ds (fun jx => x (i :: jx)))) := by
      simp only [dot, List.cons_append, sumOver, tbtranspose, tbatch1]
      rfl
    have hr : dot ((d :: ds) ++ [m, n]) (tbtranspose (d :: ds) g) x
        = sum d (fun i => dot (ds ++ [m, n]) (tbtranspose ds (fun jx => g (i :: jx))) (fun jx => x (i :: jx))) := by
      simp only [dot, List.cons_append, sumOver, tbtranspose, tbatch1]
      rfl
    rw [hl, hr]
    apply sum_congr
    intro i _
    exact ih _ _

/-! ## Softmax

`y` is the value of the softmax and `E ∘ S` the sum along its axis, broadcast back (`texpand [] sa ∘ tsumTo [] sa t`).
-/

/-- The Jacobian of softmax, `y * (dx - E (S (y * dx)))`, is symmetric. -/
theorem dot_softmax (sa t : Shape) (h : bokA sa t = true) (g y dx : T R) :
    dot t g (tmul y (tadd dx (tneg (texpand [] sa (tsumTo [] sa t (tmul y dx))))))
      = dot t (tmul y (tadd g (tneg (texpand [] sa (tsumTo [] sa t (tmul g y)))))) dx := by
  have key : dot t (tmul g y) (texpand [] sa (tsumTo [] sa t (tmul y dx)))
      = dot t (tmul (texpand [] sa (tsumTo [] sa t (tmul g y))) y) dx := by
    have e1 := dot_expand [] sa t h (tmul g y) (tsumTo [] sa t (tmul y dx))
    have e2 := dot_sumTo [] sa t h (tsumTo [] sa t (tmul g y)) (tmul y dx)
    rw [List.nil_append] at e1 e2
    rw [e1, e2]
    exact dot_congr t (fun ix => by simp only [tmul]; rw [rmul_assoc])
  have hl : dot t g (tmul y (tadd dx (tneg (texpand [] sa (tsumTo [] sa t (tmul y dx))))))
      = dot t (tmul g y) dx + -dot t (tmul g y) (texpand [] sa (tsumTo [] sa t (tmul y dx))) := by
    rw [← dot_neg_right, ← dot_add_right]
    exact dot_congr t (fun ix => by simp only [tmul, tadd, tneg]; rw [rmul_assoc])
  have hr : dot t (tmul y (tadd g (tneg (texpand [] sa (tsumTo [] sa t (tmul g y)))))) dx
      = dot t (tmul g y) dx + -dot t (tmul (texpand [] sa (tsumTo [] sa t (tmul g y))) y) dx := by
    rw [← dot_neg_left, ← dot_add_left]
    exact dot_congr t (fun ix => by
      simp only [tmul, tadd, tneg]
      rw [rmul_add, rmul_neg, rmul_comm (y ix) (g ix), rmul_comm (y ix)])
  rw [hl, hr, key]

/-- The Jacobian of log-softmax, `dx - E (S (p * dx))` with `p = exp y`, against its transpose `g - E (S g) * p`. -/
theorem dot_logsoftmax (sa t : Shape) (h : bokA sa t = true) (g p dx : T R) :
    dot t g (tadd dx (tneg (texpand [] sa (tsumTo [] sa t (tmul p dx)))))
      = dot t (tadd g (tneg (tmul (texpand [] sa (tsumTo [] sa t g)) p))) dx := by
  have key : dot t g (texpand [] sa (tsumTo [] sa t (tmul p dx)))
      = dot t (tmul (texpand [] sa (tsumTo [] sa t g)) p) dx := by
    have e1 := dot_expand [] sa t h g (tsumTo [] sa t (tmul p dx))
    have e2 := dot_sumTo [] sa t h (tsumTo [] sa t g) (tmul p dx)
    rw [List.nil_append] at e1 e2
    rw [e1, e2]
    exact dot_congr t (fun ix => by simp only [tmul]; rw [rmul_assoc])
  rw [dot_add_right, dot_neg_right, dot_add_left, dot_neg_left, key]

/-! ## Reshape

A reshape keeps the entries in row-major order: entry `ix'` of the result is the entry of the source with the same
flat position.
-/

/-- The number of entries of a shape. -/
def prod : Shape → Nat
  | [] => 1
  | d :: ds => d * prod ds

/-- The row-major position of an index. -/
def flat : Shape → Idx → Nat
  | _ :: ds, i :: ix => i * prod ds + flat ds ix
  | _, _ => 0

/-- The index at a row-major position. -/
def unflat : Shape → Nat → Idx
  | [], _ => []
  | _ :: ds, k => (k / prod ds) :: unflat ds (k % prod ds)

def treshape (s s' : Shape) (a : T R) : T R := fun ix' => a (unflat s (flat s' ix'))

theorem sum_append (a b : Nat) (f : Nat → R) : sum (a + b) f = sum a f + sum b (fun r => f (a + r)) := by
  induction b with
  | zero => simp only [Nat.add_zero, sum]; rw [radd_zero]
  | succ b ih =>
    show sum (a + b) f + f (a + b) = sum a f + (sum b (fun r => f (a + r)) + f (a + b))
    rw [ih, radd_assoc]

theorem sum_mul_split (d m : Nat) (f : Nat → R) :
    sum (d * m) f = sum d (fun i => sum m (fun r => f (i * m + r))) := by
  induction d with
  | zero => rw [Nat.zero_mul]; rfl
  | succ d ih =>
    rw [Nat.succ_mul, sum_append, ih]
    rfl

/-- A sum over a shape is the sum over its row-major positions. -/
theorem sumOver_flat (s : Shape) (f : Idx → R) : sumOver s f = sum (prod s) (fun k => f (unflat s k)) := by
  induction s generalizing f with
  | nil =>
    show f [] = sum 1 (fun _ => f [])
    rw [sum_one]
  | cons d ds ih =>
    show sum d (fun i => sumOver ds (fun ix => f (i :: ix)))
      = sum (d * prod ds) (fun k => f ((k / prod ds) :: unflat ds (k % prod ds)))
    rw [sum_mul_split]
    apply sum_congr
    intro i _
    rw [ih]
    apply sum_congr
    intro r hr
    have hpos : 0 < prod ds := Nat.lt_of_le_of_lt (Nat.zero_le r) hr
    have e1 : (i * prod ds + r) / prod ds = i := by
      rw [Nat.add_comm, Nat.add_mul_div_right _ _ hpos, Nat.div_eq_of_lt hr, Nat.zero_add]
    have e2 : (i * prod ds + r) % prod ds = r := by
      rw [Nat.add_comm, Nat.add_mul_mod_self_right, Nat.mod_eq_of_lt hr]
    rw [e1, e2]

theorem flat_unflat (s : Shape) (k : Nat) (h : k < prod s) : flat s (unflat s k) = k := by
  induction s generalizing k with
  | nil =>
    show 0 = k
    have : k < 1 := h
    omega
  | cons d ds ih =>
    show k / prod ds * prod ds + flat ds (unflat ds (k % prod ds)) = k
    have hpos : 0 < prod ds := by
      cases Nat.eq_zero_or_pos (prod ds) with
      | inl h0 =>
        have h' : k < d * prod ds := h
        rw [h0, Nat.mul_zero] at h'
        exact absurd h' (Nat.not_lt_zero k)
      | inr hp => exact hp
    rw [ih _ (Nat.mod_lt _ hpos), Nat.mul_comm]
    exact Nat.div_add_mod k (prod ds)

/-- A reshape is undone by the reshape back, which is its adjoint. -/
theorem dot_reshape (s s' : Shape) (h : prod s = prod s') (g x : T R) :
    dot s' g (treshape s s' x) = dot s (treshape s' s g) x := by
  have hl : dot s' g (treshape s s' x)
      = sum (prod s') (fun k => g (unflat s' k) * x (unflat s k)) := by
    unfold dot treshape
    rw [sumOver_flat]
    apply sum_congr
    intro k hk
    rw [flat_unflat s' k hk]
  have hr : dot s (treshape s' s g) x
      = sum (prod s) (fun k => g (unflat s' k) * x (unflat s k)) := by
    unfold dot treshape
    rw [sumOver_flat]
    apply sum_congr
    intro k hk
    rw [flat_unflat s k hk]
  rw [hl, hr, h]

/-! ## Reading through an index table, and its adjoint

`ttake1 tb a` is the vector whose entry `j` is entry `tb[j]` of `a`, or zero where the table has no index (padding).
`tput1 tb g` adds each entry `j` of `g` into entry `tb[j]`. Both are lifted over leading axes with `tbatch1`.
-/

def ttake1 (tb : List (Option Nat)) (a : T R) : T R := fun ix =>
  match ix with
  | [j] =>
    match tb.getD j none with
    | some i => a [i]
    | none => 0
  | _ => 0

def tput1 (tb : List (Option Nat)) (g : T R) : T R := fun ix =>
  match ix with
  | [i] => sum tb.length (fun j => if tb.getD j none = some i then g [j] else 0)
  | _ => 0

/-- Whether every index in the table is below `n`. -/
def tableOk (n : Nat) : List (Option Nat) → Bool
  | [] => true
  | some k :: tb => decide (k < n) && tableOk n tb
  | none :: tb => tableOk n tb

theorem tableOk_lt {n : Nat} {tb : List (Option Nat)} (h : tableOk n tb = true) {j i : Nat}
    (hj : tb.getD j none = some i) : i < n := by
  induction tb generalizing j with
  | nil => simp at hj
  | cons e tb ih =>
    cases j with
    | zero =>
      simp only [List.getD_cons_zero] at hj
      subst hj
      simp only [tableOk, Bool.and_eq_true, decide_eq_true_eq] at h
      exact h.1
    | succ j =>
      simp only [List.getD_cons_succ] at hj
      cases e with
      | none => exact ih (by simpa [tableOk] using h) hj
      | some k =>
        simp only [tableOk, Bool.and_eq_true, decide_eq_true_eq] at h
        exact ih h.2 hj

/-- A sum with one term picked out by an equality test. -/
theorem sum_pick {n i0 : Nat} (h : i0 < n) (c : R) (f : Nat → R) :
    sum n (fun i => (if i0 = i then c else 0) * f i) = c * f i0 := by
  have e := sum_update h (f := fun _ => (0 : R)) (g := fun i => (if i0 = i then c else 0) * f i)
    (c := c * f i0)
    (fun j hj => by
      have : ¬ i0 = j := fun e => hj e.symm
      simp only [if_neg this]
      exact rzero_mul _)
    (by simp only [if_true]; exact (rzero_add _).symm)
  rw [e, sum_zero, rzero_add]

theorem dot_take1 (n : Nat) (tb : List (Option Nat)) (h : tableOk n tb = true) (g x : T R) :
    dot [tb.length] g (ttake1 tb x) = dot [n] (tput1 tb g) x := by
  have hr : dot [n] (tput1 tb g) x
      = sum tb.length (fun j => sum n (fun i => (if tb.getD j none = some i then g [j] else 0) * x [i])) := by
    simp only [dot, sumOver, tput1]
    rw [← sum_swap]
    apply sum_congr
    intro i _
    rw [sum_mul]
  rw [hr]
  simp only [dot, sumOver, ttake1]
  apply sum_congr
  intro j _
  cases hj : tb.getD j none with
  | none =>
    simp only [reduceCtorEq, if_false]
    have z : (fun i => (0 : R) * x [i]) = (fun _ => (0 : R)) := funext (fun i => rzero_mul _)
    rw [z, sum_zero, rmul_zero]
  | some i0 =>
    simp only [Option.some.injEq]
    exact (sum_pick (tableOk_lt h hj) (g [j]) (fun i => x [i])).symm

/-- An adjoint pair stays one when both are applied slice by slice along leading axes. -/
theorem dot_batch1 (f f' : T R → T R) (s1 s2 : Shape)
    (h : ∀ g x : T R, dot s1 g (f x) = dot s2 (f' g) x) (bs : Shape) (g x : T R) :
    dot (bs ++ s1) g (tbatch1 f bs x) = dot (bs ++ s2) (tbatch1 f' bs g) x := by
  induction bs generalizing g x with
  | nil => exact h g x
  | cons d ds ih =>
    have hl : dot ((d :: ds) ++ s1) g (tbatch1 f (d :: ds) x)
        = sum d (fun i => dot (ds ++ s1) (fun jx => g (i :: jx)) (tbatch1 f ds (fun jx => x (i :: jx)))) := by
      simp only [dot, List.cons_append, sumOver, tbatch1]
      rfl
    have hr : dot ((d :: ds) ++ s2) (tbatch1 f' (d :: ds) g) x
        = sum d (fun i => dot (ds ++ s2) (tbatch1 f' ds (fun jx => g (i :: jx))) (fun jx => x (i :: jx))) := by
      simp only [dot, List.cons_append, sumOver, tbatch1]
      rfl
    rw [hl, hr]
    apply sum_congr
    intro i _
    exact ih _ _

def ttake (bs : Shape) (tb : List (Option Nat)) (a : T R) : T R := tbatch1 (ttake1 tb) bs a
def tput (bs : Shape) (tb : List (Option Nat)) (g : T R) : T R := tbatch1 (tput1 tb) bs g

theorem dot_take (bs : Shape) (n : Nat) (tb : List (Option Nat)) (h : tableOk n tb = true) (g x : T R) :
    dot (bs ++ [tb.length]) g (ttake bs tb x) = dot (bs ++ [n]) (tput bs tb g) x :=
  dot_batch1 (ttake1 tb) (tput1 tb) [tb.length] [n] (dot_take1 n tb h) bs g x

theorem dot_put (bs : Shape) (n : Nat) (tb : List (Option Nat)) (h : tableOk n tb = true) (g x : T R) :
    dot (bs ++ [n]) g (tput bs tb x) = dot (bs ++ [tb.length]) (ttake bs tb g) x := by
  rw [dot_comm, ← dot_take bs n tb h, dot_comm]

/-! ## Dropping the ends of an axis, and padding with zeros

`tdrop1 b a` leaves out the first `b` places of the first axis; how many it leaves out at the end is in the shape of
the result. `tpad1 b n g` puts the `n` places of `g` after `b` zeros, and zeros after them. There is no table, so the
size of the axis may be one that is only known when the program runs.
-/

def tdrop1 (b : Nat) (a : T R) : T R := fun ix =>
  match ix with
  | i :: r => a ((b + i) :: r)
  | [] => 0

def tpad1 (b n : Nat) (g : T R) : T R := fun ix =>
  match ix with
  | i :: r => if b ≤ i ∧ i < b + n then g ((i - b) :: r) else 0
  | [] => 0

theorem dot_drop1 (b n e : Nat) (post : Shape) (g x : T R) :
    dot (n :: post) g (tdrop1 b x) = dot ((b + n + e) :: post) (tpad1 b n g) x := by
  have zero : ∀ i, ¬ (b ≤ i ∧ i < b + n) →
      sumOver post (fun r => tpad1 b n g (i :: r) * x (i :: r)) = 0 := by
    intro i hi
    have : (fun r => tpad1 b n g (i :: r) * x (i :: r)) = fun _ => (0 : R) := by
      funext r
      simp only [tpad1]
      rw [if_neg hi, rzero_mul]
    rw [this, sumOver_zero]
  show sum n (fun i => sumOver post (fun r => g (i :: r) * x ((b + i) :: r)))
    = sum (b + n + e) (fun i => sumOver post (fun r => tpad1 b n g (i :: r) * x (i :: r)))
  rw [sum_append, sum_append]
  have h1 : sum b (fun i => sumOver post (fun r => tpad1 b n g (i :: r) * x (i :: r))) = 0 := by
    rw [sum_congr (g := fun _ => (0 : R)) (fun i hi => zero i (fun h => absurd h.1 (Nat.not_le_of_lt hi))), sum_zero]
  have h3 : sum e (fun k => sumOver post (fun r => tpad1 b n g ((b + n + k) :: r) * x ((b + n + k) :: r))) = 0 := by
    rw [sum_congr (g := fun _ => (0 : R)) (fun i _ => zero (b + n + i) (fun h => absurd h.2 (Nat.not_lt_of_le (Nat.le_add_right _ _)))), sum_zero]
  rw [h1, h3, radd_zero, rzero_add]
  apply sum_congr
  intro i hi
  have hc : b ≤ b + i ∧ b + i < b + n := ⟨Nat.le_add_right _ _, Nat.add_lt_add_left hi b⟩
  have hs : b + i - b = i := Nat.add_sub_cancel_left b i
  congr 1
  funext r
  simp only [tpad1]
  rw [if_pos hc, hs]

def tdrop (bs : Shape) (b : Nat) (a : T R) : T R := tbatch1 (tdrop1 b) bs a
def tpad (bs : Shape) (b n : Nat) (g : T R) : T R := tbatch1 (tpad1 b n) bs g

theorem dot_drop (bs : Shape) (b n e : Nat) (post : Shape) (g x : T R) :
    dot (bs ++ n :: post) g (tdrop bs b x) = dot (bs ++ (b + n + e) :: post) (tpad bs b n g) x :=
  dot_batch1 (tdrop1 b) (tpad1 b n) (n :: post) ((b + n + e) :: post) (dot_drop1 b n e post) bs g x

theorem dot_pad (bs : Shape) (b n e : Nat) (post : Shape) (g x : T R) :
    dot (bs ++ (b + n + e) :: post) g (tpad bs b n x) = dot (bs ++ n :: post) (tdrop bs b g) x := by
  rw [dot_comm, ← dot_drop bs b n e post, dot_comm]

end Nfcxx.Autograd
