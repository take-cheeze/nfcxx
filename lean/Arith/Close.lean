import Arith.Reach

/-!
Which operators keep two tensors close.

`Close t r a b` is the test for equal outputs, `|a - b| ≤ t + r * |b|`. That the inputs of an operator pass it does not
mean that its outputs do: a multiplication by 1000 makes the difference 1000 times as great. For the greatest or least
of some elements it does (`greatest_close`, `least_close`), when `0 ≤ t` and `0 ≤ r ≤ 1`. Relu, Clip and MaxPool are
such, a limit being an element that is the same in both (`close_self`), and so is every operator that only picks or
moves elements.
-/

namespace Nfcxx.Arith.Affine
open Nfcxx.Autograd

section
variable {R : Type} [Reals R]

local instance closeLE : LE R := ⟨Reals.le⟩

/-- `y` is `|b|`. -/
def IsAbs (b y : R) : Prop := (0 ≤ b ∧ y = b) ∨ (b ≤ 0 ∧ y = -b)

def Close (t r a b : R) : Prop := ∃ y, IsAbs b y ∧ a + -b ≤ t + r * y ∧ b + -a ≤ t + r * y

/-- `y` is the least element of a list. -/
def Least (xs : List R) (y : R) : Prop := y ∈ xs ∧ ∀ x ∈ xs, y ≤ x

theorem abs_nonneg {b y : R} (h : IsAbs b y) : 0 ≤ y := by
  cases h with
  | inl h => rw [h.2]; exact h.1
  | inr h => rw [h.2]; have := neg_le h.1; rwa [neg_zero] at this

theorem close_self {t r : R} (ht : 0 ≤ t) (hr : 0 ≤ r) {c y : R} (h : IsAbs c y) : Close t r c c := by
  have : (0 : R) ≤ t + r * y := by
    have a := mul_le hr (abs_nonneg h)
    rw [rmul_zero] at a
    have := add_le ht a
    rwa [rzero_add] at this
  exact ⟨y, h, by rwa [radd_neg], by rwa [radd_neg]⟩

/-- `r * |b|` grows no faster than `b`. -/
theorem abs_slow {r : R} (hr : 0 ≤ r) (h1 : r ≤ 1) {b c y z : R} (hb : IsAbs b y) (hc : IsAbs c z) (h : b ≤ c) :
    r * y + -(r * z) ≤ c + -b ∧ r * z + -(r * y) ≤ c + -b := by
  have hd : (0 : R) ≤ c + -b := by have := add_le h (le_refl (-b)); rwa [radd_neg] at this
  have cut : ∀ {d : R}, 0 ≤ d → d ≤ c + -b → r * d ≤ c + -b := by
    intro d h0 h'
    have := mul_le h0 h1
    rw [rmul_one, rmul_comm] at this
    exact le_trans this h'
  have down : ∀ {d : R}, 0 ≤ d → -(r * d) ≤ c + -b := by
    intro d h0
    have := neg_le (mul_le hr h0)
    rw [rmul_zero, neg_zero] at this
    exact le_trans this hd
  have both : ∀ {p q d : R}, 0 ≤ d → d ≤ c + -b → p + -q = d → r * p + -(r * q) ≤ c + -b ∧ r * q + -(r * p) ≤ c + -b := by
    intro p q d h0 h' e
    have e1 : r * p + -(r * q) = r * d := by rw [← e, rmul_add, rmul_neg]
    have e2 : r * q + -(r * p) = -(r * d) := by rw [← e1, neg_add, neg_neg, radd_comm]
    rw [e1, e2]
    exact ⟨cut h0 h', down h0⟩
  have swap : ∀ {p q : R}, r * q + -(r * p) ≤ c + -b ∧ r * p + -(r * q) ≤ c + -b →
      r * p + -(r * q) ≤ c + -b ∧ r * q + -(r * p) ≤ c + -b := fun h => ⟨h.2, h.1⟩
  cases hb with
  | inl hb => cases hc with
    | inl hc => rw [hb.2, hc.2]; exact swap (both hd (le_refl _) rfl)
    | inr hc =>
      -- both are 0
      rw [hb.2, hc.2]
      have a : r * b ≤ r * c := mul_le hr h
      have b0 := mul_le hr hb.1
      have c0 := mul_le hr hc.1
      rw [rmul_zero] at b0 c0
      have nb := neg_le b0
      have nc := neg_le c0
      rw [neg_zero] at nb nc
      rw [rmul_neg, neg_neg]
      refine ⟨le_trans ?_ hd, le_trans ?_ hd⟩
      · have := add_le (le_trans a c0) c0; rwa [radd_zero] at this
      · have := add_le (neg_le (le_trans b0 a)) nb; rwa [neg_zero, radd_zero] at this
  | inr hb => cases hc with
    | inl hc =>
      rw [hb.2, hc.2]
      have nb := neg_le hb.1
      rw [neg_zero] at nb
      have cb : c ≤ c + -b := by have := add_le (le_refl c) nb; rwa [radd_zero] at this
      have bb : -b ≤ c + -b := by have := add_le hc.1 (le_refl (-b)); rwa [rzero_add] at this
      have one : ∀ {p q : R}, 0 ≤ p → p ≤ c + -b → 0 ≤ q → r * p + -(r * q) ≤ c + -b := by
        intro p q p0 hp q0
        have a := neg_le (mul_le hr q0)
        rw [rmul_zero, neg_zero] at a
        have := add_le (cut p0 hp) a
        rwa [radd_zero] at this
      exact ⟨one nb bb hc.1, one hc.1 cb nb⟩
    | inr hc =>
      rw [hb.2, hc.2]
      exact both hd (le_refl _) (by rw [neg_neg, radd_comm])

theorem close_neg {t r a b : R} (h : Close t r a b) : Close t r (-a) (-b) := by
  obtain ⟨y, hy, h1, h2⟩ := h
  refine ⟨y, ?_, ?_, ?_⟩
  · cases hy with
    | inl h => exact Or.inr ⟨by have := neg_le h.1; rwa [neg_zero] at this, by rw [neg_neg]; exact h.2⟩
    | inr h => exact Or.inl ⟨by have := neg_le h.1; rwa [neg_zero] at this, h.2⟩
  · rw [neg_neg, radd_comm]; exact h2
  · rw [neg_neg, radd_comm]; exact h1

/-- Of the pairs `zs`, the greatest first element and the greatest second one. -/
theorem greatest_close {t r : R} (hr : 0 ≤ r) (h1 : r ≤ 1) {zs : List (R × R)} {a b : R}
    (hz : ∀ z ∈ zs, Close t r z.1 z.2) (ha : Greatest (zs.map Prod.fst) a) (hb : Greatest (zs.map Prod.snd) b) :
    Close t r a b := by
  obtain ⟨p, hp, ep⟩ := List.mem_map.mp ha.1
  obtain ⟨q, hq, eq⟩ := List.mem_map.mp hb.1
  obtain ⟨y, hy, _, y2⟩ := hz q hq
  obtain ⟨x, hx, x1, _⟩ := hz p hp
  have pb : p.2 ≤ b := hb.2 _ (List.mem_map.mpr ⟨p, hp, rfl⟩)
  have qa : q.1 ≤ a := ha.2 _ (List.mem_map.mpr ⟨q, hq, rfl⟩)
  subst ep eq
  refine ⟨y, hy, ?_, le_trans (add_le (le_refl _) (neg_le qa)) y2⟩
  -- `p.1 ≤ p.2 + t + r |p.2|`, and the right side is at most the same for `q.2`
  have s := add_le x1 (abs_slow hr h1 hx hy pb).1
  have s := add_le s (le_refl (p.2 + -q.2 + r * y))
  have e1 : p.1 + -p.2 + (r * x + -(r * y)) + (p.2 + -q.2 + r * y) = p.1 + -q.2 + r * x := by
    have : ∀ u v w : R, u + -v + (w + -(r * y)) + (v + -q.2 + r * y) = u + -q.2 + w + ((v + -v) + (r * y + -(r * y))) := by
      intro u v w; simp only [radd_assoc, radd_left_comm, radd_comm]
    rw [this, radd_neg, radd_neg, radd_zero, radd_zero]
  have e2 : t + r * x + (q.2 + -p.2) + (p.2 + -q.2 + r * y) = t + r * y + r * x := by
    have : ∀ u v : R, t + r * x + (u + -v) + (v + -u + r * y) = t + r * y + r * x + ((u + -u) + (v + -v)) := by
      intro u v; simp only [radd_assoc, radd_left_comm, radd_comm]
    rw [this, radd_neg, radd_neg, radd_zero, radd_zero]
  rw [e1, e2] at s
  have := add_le s (le_refl (-(r * x)))
  rwa [radd_assoc, radd_neg, radd_zero, radd_assoc, radd_neg, radd_zero] at this

theorem least_close {t r : R} (hr : 0 ≤ r) (h1 : r ≤ 1) {zs : List (R × R)} {a b : R}
    (hz : ∀ z ∈ zs, Close t r z.1 z.2) (ha : Least (zs.map Prod.fst) a) (hb : Least (zs.map Prod.snd) b) :
    Close t r a b := by
  have flip : ∀ (g : R × R → R) (y : R), Least (zs.map g) y →
      Greatest ((zs.map (fun z => (-z.1, -z.2))).map (fun z => -g (-z.1, -z.2))) (-y) := by
    intro g y h
    simp only [List.map_map]
    have e : ((fun z : R × R => -g (-z.1, -z.2)) ∘ fun z => (-z.1, -z.2)) = fun z => -g z := by
      funext z; simp only [Function.comp, neg_neg]
    rw [e]
    refine ⟨?_, ?_⟩
    · obtain ⟨z, hz, e⟩ := List.mem_map.mp h.1
      exact List.mem_map.mpr ⟨z, hz, by rw [e]⟩
    · intro x hx
      obtain ⟨z, hz, e⟩ := List.mem_map.mp hx
      rw [← e]
      exact neg_le (h.2 _ (List.mem_map.mpr ⟨z, hz, rfl⟩))
  have fa := flip Prod.fst a ha
  have fb := flip Prod.snd b hb
  simp only [neg_neg] at fa fb
  have := greatest_close hr h1 (zs := zs.map (fun z => (-z.1, -z.2))) (t := t) (by
    intro z hz'
    obtain ⟨w, hw, e⟩ := List.mem_map.mp hz'
    rw [← e]
    exact close_neg (hz w hw)) fa fb
  have := close_neg this
  simpa only [neg_neg] using this

end

/-! ### Functions that never make a difference greater -/

/-- The output of a function between `lo` and `hi`. -/
def gentle (lo hi : Dyad) (F : Fact) : Fact := ⟨some (lo, hi), F.err⟩

section
variable {R : Type} [Reals R]

local instance gentleLE : LE R := ⟨Reals.le⟩

/-- `f` makes one element of all of `xs`. When it takes elements that are within `e` of each other to outputs within `e`,
and its outputs are between `lo` and `hi`, then `gentle` is right. Both are assumed of Sigmoid, Tanh and Softmax. -/
theorem gentle_holds {lo hi : Dyad} {F : Fact} {f : List R → R} {zs : List (R × R)} (hz : ∀ z ∈ zs, Holds F z)
    (range : ∀ xs, val lo ≤ f xs ∧ f xs ≤ val hi)
    (slow : ∀ (e : R) (zs : List (R × R)), (∀ z ∈ zs, -e ≤ z.1 + -z.2 ∧ z.1 + -z.2 ≤ e) →
      -e ≤ f (zs.map Prod.fst) + -f (zs.map Prod.snd) ∧ f (zs.map Prod.fst) + -f (zs.map Prod.snd) ≤ e) :
    Holds (gentle lo hi F) (f (zs.map Prod.fst), f (zs.map Prod.snd)) := by
  refine ⟨?_, slow _ zs (fun z h => (hz z h).2)⟩
  intro a b e
  simp only [gentle, Option.some.injEq, Prod.mk.injEq] at e
  obtain ⟨rfl, rfl⟩ := e
  exact range _

end

end Nfcxx.Arith.Affine
