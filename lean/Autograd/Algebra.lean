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

end Nfcxx.Autograd
