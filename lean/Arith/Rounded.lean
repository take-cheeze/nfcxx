import Arith.Reach

/-!
Two layers whose constants differ by rounding alone.

A bound on the difference of two networks (`Reach.lean`) grows with the depth. This is about one layer, whatever its
input is, so the depth does not matter: `rounded r p` says that no weight of the second layer is further from that of the
first than `r` times its magnitude, and the constant that is added no further than `r` times the magnitudes it is
made of. `rounded_holds` is what follows: on the same input, the outputs differ by at most `r` times the sum of the
magnitudes of all terms that the first layer adds up. Computing the first layer in floats is as far off for an `r` of a
few roundings.
-/

namespace Nfcxx.Arith.Affine
open Nfcxx.Autograd

def mag (a : Dyad) : Dyad := if less0 a then minus a else a

def mags : List (Dyad × Dyad) → List (Dyad × Dyad)
  | [] => []
  | (s, t) :: ps => (mag s, mag t) :: mags ps

/-- The first layer with the magnitude of each constant. -/
def magnitudes (p : Pair) : Pair := ⟨mags p.weights, mag p.bias, mag p.bias, mags p.post, mags p.post⟩

/-- `r` times the magnitude of each weight, after the scales `s`, is at least the difference. -/
def roundedWeights (r f g s : Dyad) : List (Dyad × Dyad) → Bool
  | [] => true
  | (w, w') :: ws =>
    if atMost (mag (plus (times f w) (minus (times g w')))) (times r (times (mag w) s)) then roundedWeights r f g s ws
    else false

def rounded (r : Dyad) (p : Pair) : Bool :=
  let f := compose p.post one zero
  let g := compose p.post' one zero
  let s := compose (mags p.post) one zero
  let c := plus (plus (times p.bias f.1) f.2) (minus (plus (times p.bias' g.1) g.2))
  if atMost (mag c) (times r (plus (times (mag p.bias) s.1) s.2)) then roundedWeights r f.1 g.1 s.1 p.weights else false

/-! ### Proofs -/

section
variable {R : Type} [Reals R]

local instance : LE R := ⟨Reals.le⟩

/-- `|x k| ≤ a k` for each element, `a` being magnitudes. -/
inductive Under : List R → List R → Prop
  | nil : Under [] []
  | cons {x a : R} {xs as : List R} : 0 ≤ a → -a ≤ x → x ≤ a → Under xs as → Under (x :: xs) (a :: as)

theorem mag_nonneg (a : Dyad) : (0 : R) ≤ val (mag a) := by
  apply val_nonneg
  unfold mag
  split
  · rename_i h; simp [less0] at h; simp only [minus]; omega
  · rename_i h; simp [less0] at h; omega

theorem mag_bounds (d : Dyad) : -(val (mag d) : R) ≤ val d ∧ (val d : R) ≤ val (mag d) := by
  have hp := mag_nonneg (R := R) d
  have hn := neg_le hp
  rw [neg_zero] at hn
  unfold mag at *
  split
  · rename_i h
    simp only [h, ite_true] at hp hn
    rw [val_minus, neg_neg] at *
    exact ⟨le_refl _, le_trans hn hp⟩
  · rename_i h
    simp only [h] at hp hn
    exact ⟨le_trans hn hp, le_refl _⟩

theorem mag_term (d : Dyad) {x a : R} (h1 : -a ≤ x) (h2 : x ≤ a) :
    -(val (mag d) * a) ≤ val d * x ∧ val d * x ≤ val (mag d) * a := by
  have hp := mag_nonneg (R := R) d
  unfold mag at *
  split
  · rename_i h
    simp only [h, ite_true] at hp
    have a1 := neg_le (mul_le hp h1)
    have a2 := neg_le (mul_le hp h2)
    rw [val_minus] at *
    simp only [rneg_mul, rmul_neg, neg_neg] at *
    exact ⟨a2, a1⟩
  · rename_i h
    simp only [h] at hp
    have a1 := mul_le hp h1
    rw [rmul_neg] at a1
    exact ⟨a1, mul_le hp h2⟩

theorem roundedWeights_sound (r f g s : Dyad) : ∀ (ws : List (Dyad × Dyad)) (xs as : List R),
    roundedWeights r f g s ws = true → Under xs as →
      -(val r * (weighted Prod.fst (mags ws) as * val s)) ≤ gaps f g ws xs ∧
        gaps f g ws xs ≤ val r * (weighted Prod.fst (mags ws) as * val s) := by
  have z : -((val r : R) * (0 * val s)) ≤ 0 ∧ (0 : R) ≤ val r * (0 * val s) := by
    rw [rzero_mul, rmul_zero, neg_zero]; exact ⟨le_refl _, le_refl _⟩
  intro ws
  induction ws with
  | nil => intro xs as _ _; simp only [mags, gaps, weighted]; exact z
  | cons w ws ih =>
    obtain ⟨w, w'⟩ := w
    intro xs as h hu
    cases hu with
    | nil => simp only [mags, gaps, weighted]; exact z
    | cons h0 h1 h2 hu =>
      rename_i x a xs as
      simp only [roundedWeights] at h
      split at h
      · rename_i hw
        have hw := atMost_sound (R := R) hw
        rw [val_times, val_times] at hw
        have := ih xs as h hu
        have t := mag_term (R := R) (gap f g (w, w')) h1 h2
        have big := mul_le h0 hw
        simp only [mags, gaps, weighted]
        have e : (val r : R) * ((val (mag w) * a + weighted Prod.fst (mags ws) as) * val s) =
            a * (val r * (val (mag w) * val s)) + val r * (weighted Prod.fst (mags ws) as * val s) := by
          rw [radd_mul, rmul_add]
          congr 1
          simp only [rmul_assoc, rmul_left_comm, rmul_comm]
        have big : (val (mag (gap f g (w, w'))) : R) * a ≤ a * (val r * (val (mag w) * val s)) := by
          rw [rmul_comm]; exact big
        rw [e, neg_add]
        exact ⟨add_le (le_trans (neg_le big) t.1) this.1, add_le (le_trans t.2 big) this.2⟩
      · cases h

/-- On one input, the second layer is off by at most `r` times what the first adds up, all terms taken as magnitudes. -/
theorem rounded_holds {r : Dyad} {p : Pair} (h : rounded r p = true) {xs as : List R} (hu : Under xs as) :
    -(val r * output (magnitudes p) as) ≤ output p xs + -output' p xs ∧
      output p xs + -output' p xs ≤ val r * output (magnitudes p) as := by
  unfold rounded at h
  simp only [output, output', magnitudes, after_eq p.post, after_eq p.post', after_eq (mags p.post)]
  generalize compose p.post one zero = f at *
  generalize compose p.post' one zero = g at *
  generalize compose (mags p.post) one zero = s at *
  simp only at h
  split at h
  · rename_i hc
    have hc := atMost_sound (R := R) hc
    have hw := roundedWeights_sound (R := R) r f.1 g.1 s.1 p.weights xs as h hu
    have e : (weighted Prod.fst p.weights xs + val p.bias) * val f.1 + val f.2 +
        -((weighted Prod.snd p.weights xs + val p.bias') * val g.1 + val g.2) =
        val (plus (plus (times p.bias f.1) f.2) (minus (plus (times p.bias' g.1) g.2))) + gaps f.1 g.1 p.weights xs := by
      rw [gaps_eq]
      simp only [val_plus, val_minus, val_times, radd_mul, neg_add]
      simp only [radd_assoc, radd_left_comm, radd_comm]
    rw [e]
    generalize plus (plus (times p.bias f.1) f.2) (minus (plus (times p.bias' g.1) g.2)) = c at *
    have b := mag_bounds (R := R) c
    rw [val_times, val_plus, val_times] at hc
    have e2 : (val r : R) * ((weighted Prod.fst (mags p.weights) as + val (mag p.bias)) * val s.1 + val s.2) =
        val r * (val (mag p.bias) * val s.1 + val s.2) + val r * (weighted Prod.fst (mags p.weights) as * val s.1) := by
      rw [← rmul_add, radd_mul]
      simp only [radd_assoc, radd_left_comm, radd_comm]
    rw [e2, neg_add]
    exact ⟨add_le (le_trans (neg_le hc) b.1) hw.1, add_le (le_trans b.2 hc) hw.2⟩
  · cases h

end

end Nfcxx.Arith.Affine
