import Arith.Affine

/-!
How far apart two networks can be, carried from operator to operator.

A `Fact` is about one tensor of each network, element by element: the range of the first network's element, if known,
and the greatest difference to the second network's. Each rule takes the facts of the inputs of an operator and gives
one of its output: `layer_holds` for a Conv, MatMul or Gemm whose constants differ between the networks (`Affine.lean`),
and rules for lower and upper limits (Relu, Clip), sums, negation, maxima, means and elements taken from several
tensors. Pooling, reshapes, transposes and Concat are such maxima, means and choices.

A layer multiplies a difference by up to the sum of its weights' magnitudes, so the bound grows with the depth. It is
right, but it need not be reached.
-/

namespace Nfcxx.Arith.Affine
open Nfcxx.Autograd

/-- `lo ≤ x ≤ hi` when there is a box, and `|x - x'| ≤ err`. -/
structure Fact where
  box : Option (Dyad × Dyad)
  err : Dyad

def least (a b : Dyad) : Dyad := if atMost a b then a else b
def greatest (a b : Dyad) : Dyad := if atMost a b then b else a

/-- With at most `keep` binary places, on the safe side. The comparison makes it safe whatever the division does. -/
def keep : Nat := 160
def cut (a : Dyad) : Dyad := if a.e ≤ keep then a else ⟨a.m / Int.ofNat (2 ^ (a.e - keep)), keep⟩
def roundDown (a : Dyad) : Dyad := let b := cut a; if atMost b a then b else a
def roundUp (a : Dyad) : Dyad := minus (roundDown (minus a))

def loosen (F : Fact) : Fact :=
  ⟨match F.box with
    | some (lo, hi) => some (roundDown lo, roundUp hi)
    | none => none, roundUp F.err⟩

/-- An element of either tensor. -/
def join (F G : Fact) : Fact :=
  ⟨match F.box, G.box with
    | some (a, b), some (c, d) => some (least a c, greatest b d)
    | _, _ => none, greatest F.err G.err⟩

/-- `u + Σ |s * w'_k|` -/
def magnitude (s : Dyad) : List (Dyad × Dyad) → Dyad → Dyad
  | [], u => u
  | w :: ws, u =>
    let d := times s w.2
    magnitude s ws (plus u (if less0 d then minus d else d))

/-- One output channel of a layer, `F` being about its input. -/
def channel (F : Fact) (p : Pair) : Option Fact :=
  let f := compose p.post one zero
  let g := compose p.post' one zero
  let first := plus (times p.bias f.1) f.2
  let c := plus first (minus (plus (times p.bias' g.1) g.2))
  let carried := times F.err (magnitude g.1 p.weights zero)
  match F.box with
  | some (lo, hi) =>
    let r := spread f.1 g.1 lo hi p.weights c c
    some ⟨some (spread f.1 zero lo hi p.weights first first), plus (greatest r.2 (minus r.1)) carried⟩
  | none => if equalWeights f.1 g.1 p.weights then some ⟨none, plus (greatest c (minus c)) carried⟩ else none

def channels (F : Fact) : List Pair → Fact → Option Fact
  | [], G => some G
  | p :: ps, G => match channel F p with
    | some H => channels F ps (join G (loosen H))
    | none => none

/-- All output channels; `none` when nothing is known about their difference. -/
def layer (F : Fact) : List Pair → Option Fact
  | [] => none
  | p :: ps => match channel F p with
    | some H => channels F ps (loosen H)
    | none => none

/-- `max x c` -/
def floorAt (c : Dyad) (F : Fact) : Option Fact :=
  if less0 F.err then none
  else some ⟨match F.box with
    | some (lo, hi) => some (greatest lo c, greatest hi c)
    | none => none, F.err⟩

/-- `-x` -/
def negate (F : Fact) : Fact :=
  ⟨match F.box with
    | some (lo, hi) => some (minus hi, minus lo)
    | none => none, F.err⟩

/-- `min x c` -/
def ceilAt (c : Dyad) (F : Fact) : Option Fact := match floorAt (minus c) (negate F) with
  | some G => some (negate G)
  | none => none

/-- `x + y` -/
def add (F G : Fact) : Fact :=
  loosen ⟨match F.box, G.box with
    | some (a, b), some (c, d) => some (plus a c, plus b d)
    | _, _ => none, plus F.err G.err⟩

/-! ### What it means -/

section
variable {R : Type} [Reals R]

local instance : LE R := ⟨Reals.le⟩

def Between (F : Fact) (x : R) : Prop := ∀ lo hi, F.box = some (lo, hi) → val lo ≤ x ∧ x ≤ val hi

def Holds (F : Fact) (z : R × R) : Prop :=
  Between F z.1 ∧ -val F.err ≤ z.1 + -z.2 ∧ z.1 + -z.2 ≤ val F.err

/-- `y` is the greater of `x` and `c`. -/
def IsMax (x c y : R) : Prop := (c ≤ x ∧ y = x) ∨ (x ≤ c ∧ y = c)
def IsMin (x c y : R) : Prop := (x ≤ c ∧ y = x) ∨ (c ≤ x ∧ y = c)

/-! ### Proofs -/

theorem neg_neg (a : R) : - -a = a := (eq_neg_of_add_eq_zero (rneg_add_self a)).symm

theorem neg_add (a b : R) : -(a + b) = -a + -b := by
  apply Eq.symm
  apply eq_neg_of_add_eq_zero
  rw [radd_add_add_comm, radd_neg, radd_neg, radd_zero]

theorem least_le (a b : Dyad) : (∀ x : R, val a ≤ x → val (least a b) ≤ x) ∧ (∀ x : R, val b ≤ x → val (least a b) ≤ x) := by
  unfold least
  cases h : atMost a b with
  | true => exact ⟨fun _ h' => h', fun _ h' => le_trans (atMost_sound h) h'⟩
  | false =>
    refine ⟨fun _ h' => le_trans ?_ h', fun _ h' => h'⟩
    exact le_of_not h
where
  le_of_not : ∀ {a b : Dyad}, atMost a b = false → (val b : R) ≤ val a := by
    intro a b h
    have h' : 0 ≤ (minus (plus b (minus a))).m := by simp [atMost, less0] at h; simp only [minus] at *; omega
    have := add_le (val_nonneg (R := R) h') (le_refl (val b))
    rwa [val_minus, val_plus, val_minus, rzero_add, neg_add, neg_neg, radd_right_comm, rneg_add_self, rzero_add] at this

theorem le_greatest (a b : Dyad) :
    (∀ x : R, x ≤ val a → x ≤ val (greatest a b)) ∧ (∀ x : R, x ≤ val b → x ≤ val (greatest a b)) := by
  unfold greatest
  cases h : atMost a b with
  | true => exact ⟨fun _ h' => le_trans h' (atMost_sound h), fun _ h' => h'⟩
  | false => exact ⟨fun _ h' => h', fun _ h' => le_trans h' (least_le.le_of_not h)⟩

theorem roundDown_le (a : Dyad) : (val (roundDown a) : R) ≤ val a := by
  unfold roundDown
  simp only
  split
  · rename_i h; exact atMost_sound h
  · exact le_refl _

theorem le_roundUp (a : Dyad) : (val a : R) ≤ val (roundUp a) := by
  have := neg_le (roundDown_le (R := R) (minus a))
  rwa [val_minus, neg_neg, ← val_minus] at this

/-- A greater bound will do. -/
theorem widen {e e' : Dyad} {d : R} (h : (val e : R) ≤ val e') (hd : -val e ≤ d ∧ d ≤ val e) :
    -val e' ≤ d ∧ d ≤ val e' := ⟨le_trans (neg_le h) hd.1, le_trans hd.2 h⟩

theorem loosen_holds {F : Fact} {z : R × R} (h : Holds F z) : Holds (loosen F) z := by
  obtain ⟨hb, he⟩ := h
  refine ⟨?_, widen (le_roundUp _) he⟩
  intro lo hi e
  simp only [loosen] at e
  split at e
  · rename_i a b hF
    simp only [Option.some.injEq, Prod.mk.injEq] at e
    obtain ⟨rfl, rfl⟩ := e
    have := hb a b hF
    exact ⟨le_trans (roundDown_le _) this.1, le_trans this.2 (le_roundUp _)⟩
  · cases e

theorem join_holds {F G : Fact} {z : R × R} (h : Holds F z ∨ Holds G z) : Holds (join F G) z := by
  refine ⟨?_, ?_⟩
  · intro lo hi e
    simp only [join] at e
    split at e
    · rename_i a b c d hF hG
      simp only [Option.some.injEq, Prod.mk.injEq] at e
      obtain ⟨rfl, rfl⟩ := e
      cases h with
      | inl h => exact ⟨(least_le a c).1 _ (h.1 a b hF).1, (le_greatest b d).1 _ (h.1 a b hF).2⟩
      | inr h => exact ⟨(least_le a c).2 _ (h.1 c d hG).1, (le_greatest b d).2 _ (h.1 c d hG).2⟩
    · cases e
  · cases h with
    | inl h => exact widen ((le_greatest F.err G.err).1 _ (le_refl _)) h.2
    | inr h => exact widen ((le_greatest F.err G.err).2 _ (le_refl _)) h.2

/-- What the differences of the inputs do to the second network's sum. -/
def moved (s : Dyad) (ws : List (Dyad × Dyad)) (zs : List (R × R)) : R :=
  (weighted Prod.snd ws (zs.map Prod.fst) + -weighted Prod.snd ws (zs.map Prod.snd)) * val s

theorem magnitude_sound (s e : Dyad) : ∀ (ws : List (Dyad × Dyad)) (zs : List (R × R)) (u : Dyad) (y : R),
    zs.length = ws.length → (∀ z ∈ zs, -val e ≤ z.1 + -z.2 ∧ z.1 + -z.2 ≤ val e) →
    (-(val e * val u) ≤ y ∧ y ≤ val e * val u) →
      -(val e * val (magnitude s ws u)) ≤ y + moved s ws zs ∧ y + moved s ws zs ≤ val e * val (magnitude s ws u) := by
  intro ws
  induction ws with
  | nil =>
    intro zs u y _ _ hy
    simp only [magnitude, moved, weighted, radd_neg, rzero_mul, radd_zero]
    exact hy
  | cons w ws ih =>
    intro zs u y hn hz hy
    cases zs with
    | nil => simp at hn
    | cons z zs =>
      have h0 := hz z (List.mem_cons_self _ _)
      simp only [magnitude, moved, List.map_cons, weighted]
      generalize hd : times s w.2 = d
      have hd' : (val d : R) = val s * val w.2 := by rw [← hd, val_times]
      -- the term of this weight
      have hterm : -(val e * val (if less0 d then minus d else d)) ≤ val d * (z.1 + -z.2) ∧
          val d * (z.1 + -z.2) ≤ val e * val (if less0 d then minus d else d) := by
        split
        · rename_i h
          have hp : 0 ≤ (minus d).m := by simp [less0] at h; simp only [minus]; omega
          have hp := val_nonneg (R := R) hp
          have a := neg_le (mul_le hp h0.1)
          have b := neg_le (mul_le hp h0.2)
          rw [val_minus] at a b ⊢
          simp only [rneg_mul, rmul_neg, neg_neg] at a b ⊢
          rw [rmul_comm (val e)]
          exact ⟨b, a⟩
        · rename_i h
          have hp : 0 ≤ d.m := by simp [less0] at h; omega
          have hp := val_nonneg (R := R) hp
          have a := mul_le hp h0.1
          have b := mul_le hp h0.2
          rw [rmul_neg] at a
          rw [rmul_comm (val e)]
          exact ⟨a, b⟩
      have hy' : -(val e * val (plus u (if less0 d then minus d else d))) ≤ y + val d * (z.1 + -z.2) ∧
          y + val d * (z.1 + -z.2) ≤ val e * val (plus u (if less0 d then minus d else d)) := by
        rw [val_plus, rmul_add, neg_add]
        exact ⟨add_le hy.1 hterm.1, add_le hy.2 hterm.2⟩
      have := ih zs _ _ (by simpa using hn) (fun z' h' => hz z' (List.mem_cons_of_mem _ h')) hy'
      have e1 : ∀ a b : R, (val w.2 * z.1 + a + -(val w.2 * z.2 + b)) * val s =
          val d * (z.1 + -z.2) + (a + -b) * val s := by
        intro a b
        rw [hd', neg_add, radd_add_add_comm, radd_mul, ← rmul_neg, ← rmul_add, rmul_comm (val s), rmul_assoc,
          rmul_assoc, rmul_comm (val s)]
      rw [e1, ← radd_assoc]
      exact this

theorem channel_holds {F G : Fact} {p : Pair} (h : channel F p = some G) (zs : List (R × R))
    (hn : zs.length = p.weights.length) (hz : ∀ z ∈ zs, Holds F z) :
    Holds G (output p (zs.map Prod.fst), output' p (zs.map Prod.snd)) := by
  unfold channel at h
  simp only at h
  have ho : ∀ xs : List R, output p xs = (weighted Prod.fst p.weights xs + val p.bias) *
      val (compose p.post one zero).1 + val (compose p.post one zero).2 := fun xs => after_eq p.post _
  have ho' : ∀ xs : List R, output' p xs = (weighted Prod.snd p.weights xs + val p.bias') *
      val (compose p.post' one zero).1 + val (compose p.post' one zero).2 := fun xs => after_eq p.post' _
  generalize compose p.post one zero = f at *
  generalize compose p.post' one zero = g at *
  -- the difference: that of the layers on the same input, and that of the inputs in the second
  have e : output p (zs.map Prod.fst) + -output' p (zs.map Prod.snd) =
      (val (plus (plus (times p.bias f.1) f.2) (minus (plus (times p.bias' g.1) g.2))) +
        gaps f.1 g.1 p.weights (zs.map Prod.fst)) +
      (weighted Prod.snd p.weights (zs.map Prod.fst) + -weighted Prod.snd p.weights (zs.map Prod.snd)) * val g.1 := by
    rw [ho, ho', gaps_eq]
    simp only [val_plus, val_minus, val_times, radd_mul, neg_add, rneg_mul]
    generalize weighted Prod.fst p.weights (zs.map Prod.fst) * val f.1 = a
    generalize weighted Prod.snd p.weights (zs.map Prod.fst) * val g.1 = b
    generalize weighted Prod.snd p.weights (zs.map Prod.snd) * val g.1 = b'
    generalize (val p.bias : R) * val f.1 = q
    generalize (val p.bias' : R) * val g.1 = q'
    generalize (val f.2 : R) = t
    generalize (val g.2 : R) = t'
    have hb : -b + (b + -b') = -b' := by rw [← radd_assoc, rneg_add_self, rzero_add]
    rw [radd_assoc (q + t + (-q' + -t')) _ _, show a + -b + (b + -b') = a + -b' from by rw [radd_assoc, hb]]
    simp only [radd_assoc, radd_left_comm, radd_comm]
  have hm := magnitude_sound (R := R) g.1 F.err p.weights zs zero 0 hn (fun z hz' => (hz z hz').2)
    (by
      have h0 : (val zero : R) = 0 := by simp only [val, zero, cast_zero, rzero_mul]
      rw [h0, rmul_zero, neg_zero]
      exact ⟨le_refl _, le_refl _⟩)
  simp only [rzero_add, moved] at hm
  have hsum : ∀ (r : Dyad) (a b : R), (-val r ≤ a ∧ a ≤ val r) →
      (-(val F.err * val (magnitude g.1 p.weights zero)) ≤ b ∧ b ≤ val F.err * val (magnitude g.1 p.weights zero)) →
      -val (plus r (times F.err (magnitude g.1 p.weights zero))) ≤ a + b ∧
        a + b ≤ val (plus r (times F.err (magnitude g.1 p.weights zero))) := by
    intro r a b ha hb
    rw [val_plus, val_times, neg_add]
    exact ⟨add_le ha.1 hb.1, add_le ha.2 hb.2⟩
  have hsides : ∀ (l u : Dyad) (a : R), val l ≤ a → a ≤ val u →
      -val (greatest u (minus l)) ≤ a ∧ a ≤ val (greatest u (minus l)) := by
    intro l u a hl hu
    refine ⟨?_, (le_greatest _ _).1 _ hu⟩
    have := neg_le ((le_greatest (R := R) u (minus l)).2 _ (le_refl _))
    rw [val_minus, neg_neg] at this
    exact le_trans this hl
  split at h
  · rename_i lo hi hF
    simp only [Option.some.injEq] at h
    subst h
    have hx : ∀ x ∈ zs.map Prod.fst, (val lo : R) ≤ x ∧ x ≤ val hi := by
      intro x hx
      obtain ⟨z, hz', rfl⟩ := List.mem_map.mp hx
      exact (hz z hz').1 lo hi hF
    have hl : (zs.map Prod.fst).length = p.weights.length := by rw [List.length_map, hn]
    refine ⟨?_, ?_⟩
    · intro a b hab
      simp only [Option.some.injEq] at hab
      generalize hfirst : plus (times p.bias f.1) f.2 = first at *
      have := spread_sound f.1 zero lo hi p.weights _ first first (val first) hl hx (le_refl _) (le_refl _)
      rw [hab] at this
      have e2 : (val first : R) + gaps f.1 zero p.weights (zs.map Prod.fst) = output p (zs.map Prod.fst) := by
        have h0 : (val zero : R) = 0 := by simp only [val, zero, cast_zero, rzero_mul]
        rw [gaps_eq, h0, rmul_zero, neg_zero, radd_zero, ho, ← hfirst, val_plus, val_times, radd_mul]
        simp only [radd_assoc, radd_left_comm, radd_comm]
      rw [e2] at this
      exact this
    · simp only
      rw [e]
      have := spread_sound f.1 g.1 lo hi p.weights _ _ _ (val (plus (plus (times p.bias f.1) f.2)
        (minus (plus (times p.bias' g.1) g.2)))) hl hx (le_refl _) (le_refl _)
      exact hsum _ _ _ (hsides _ _ _ this.1 this.2) hm
  · split at h
    · rename_i hw
      simp only [Option.some.injEq] at h
      subst h
      refine ⟨(by intro a b hab; cases hab), ?_⟩
      simp only
      rw [e, equalWeights_sound _ _ _ _ hw, radd_zero]
      exact hsum _ _ _ (hsides _ _ _ (le_refl _) (le_refl _)) hm
    · cases h

theorem channels_holds {F : Fact} : ∀ (ps : List Pair) (G H : Fact), channels F ps G = some H →
    (∀ z : R × R, Holds G z → Holds H z) ∧
    ∀ p ∈ ps, ∀ zs : List (R × R), zs.length = p.weights.length → (∀ z ∈ zs, Holds F z) →
      Holds H (output p (zs.map Prod.fst), output' p (zs.map Prod.snd)) := by
  intro ps
  induction ps with
  | nil =>
    intro G H h
    simp only [channels, Option.some.injEq] at h
    subst h
    exact ⟨fun _ h => h, fun p hp => by cases hp⟩
  | cons q ps ih =>
    intro G H h
    simp only [channels] at h
    split at h
    · rename_i K hK
      obtain ⟨h1, h2⟩ := ih _ _ h
      refine ⟨fun z hz => h1 z (join_holds (R := R) (Or.inl hz)), ?_⟩
      intro p hp zs hn hz
      cases hp with
      | head => exact h1 _ (join_holds (Or.inr (loosen_holds (channel_holds hK zs hn hz))))
      | tail _ hp => exact h2 p hp zs hn hz
    · cases h

/-- Every output element of the layer: `p` is its channel, `zs` the input elements it reads, in both networks. -/
theorem layer_holds {F G : Fact} {ps : List Pair} (h : layer F ps = some G) (p : Pair) (hp : p ∈ ps)
    (zs : List (R × R)) (hn : zs.length = p.weights.length) (hz : ∀ z ∈ zs, Holds F z) :
    Holds G (output p (zs.map Prod.fst), output' p (zs.map Prod.snd)) := by
  cases ps with
  | nil => cases hp
  | cons q ps =>
    simp only [layer] at h
    split at h
    · rename_i K hK
      obtain ⟨h1, h2⟩ := channels_holds (R := R) ps _ _ h
      cases hp with
      | head => exact h1 _ (loosen_holds (channel_holds hK zs hn hz))
      | tail _ hp => exact h2 p hp zs hn hz
    · cases h

theorem negate_holds {F : Fact} {z : R × R} (h : Holds F z) : Holds (negate F) (-z.1, -z.2) := by
  refine ⟨?_, ?_⟩
  · intro lo hi e
    simp only [negate] at e
    split at e
    · rename_i a b hF
      simp only [Option.some.injEq, Prod.mk.injEq] at e
      obtain ⟨rfl, rfl⟩ := e
      have := h.1 a b hF
      rw [val_minus, val_minus]
      exact ⟨neg_le this.2, neg_le this.1⟩
    · cases e
  · have a := neg_le h.2.1
    have b := neg_le h.2.2
    rw [neg_neg] at a
    rw [neg_add] at a b
    exact ⟨b, a⟩

theorem floorAt_holds {c : Dyad} {F G : Fact} (h : floorAt c F = some G) {z y : R × R} (hz : Holds F z)
    (h1 : IsMax z.1 (val c) y.1) (h2 : IsMax z.2 (val c) y.2) : Holds G y := by
  unfold floorAt at h
  split at h
  · cases h
  rename_i he
  simp only [Option.some.injEq] at h
  subst h
  have hp : 0 ≤ F.err.m := by simp [less0] at he; omega
  have hp := val_nonneg (R := R) hp
  have hm : -(val F.err : R) ≤ 0 := by have := neg_le hp; rwa [neg_zero] at this
  refine ⟨?_, ?_⟩
  · intro lo hi e
    simp only at e
    split at e
    · rename_i a b hF
      simp only [Option.some.injEq, Prod.mk.injEq] at e
      obtain ⟨rfl, rfl⟩ := e
      have hb := hz.1 a b hF
      have low : ∀ t : R, val a ≤ t → val c ≤ t → val (greatest a c) ≤ t := by
        intro t h h'; unfold greatest; split
        · exact h'
        · exact h
      cases h1 with
      | inl h1 => rw [h1.2]; exact ⟨low _ hb.1 h1.1, (le_greatest b c).1 _ hb.2⟩
      | inr h1 => rw [h1.2]; exact ⟨low _ (le_trans hb.1 h1.1) (le_refl _), (le_greatest b c).2 _ (le_refl _)⟩
    · cases e
  · simp only
    have sub : ∀ {a b c d : R}, a ≤ b → c ≤ d → a + -d ≤ b + -c := fun h h' => add_le h (neg_le h')
    have self : ∀ {a b : R}, a ≤ b → 0 ≤ b + -a := fun {a b} h => by have := sub h (le_refl a); rwa [radd_neg] at this
    have self' : ∀ {a b : R}, a ≤ b → a + -b ≤ 0 := fun {a b} h => by have := sub h (le_refl b); rwa [radd_neg] at this
    cases h1 with
    | inl h1 => cases h2 with
      | inl h2 => rw [h1.2, h2.2]; exact hz.2
      | inr h2 => rw [h1.2, h2.2]; exact ⟨le_trans hm (self h1.1), le_trans (sub (le_refl _) h2.1) hz.2.2⟩
    | inr h1 => cases h2 with
      | inl h2 => rw [h1.2, h2.2]; exact ⟨le_trans hz.2.1 (sub h1.1 (le_refl _)), le_trans (self' h2.1) hp⟩
      | inr h2 => rw [h1.2, h2.2, radd_neg]; exact ⟨hm, hp⟩

theorem ceilAt_holds {c : Dyad} {F G : Fact} (h : ceilAt c F = some G) {z y : R × R} (hz : Holds F z)
    (h1 : IsMin z.1 (val c) y.1) (h2 : IsMin z.2 (val c) y.2) : Holds G y := by
  unfold ceilAt at h
  split at h
  · rename_i K hK
    simp only [Option.some.injEq] at h
    subst h
    have flip : ∀ {x y : R}, IsMin x (val c) y → IsMax (-x) (val (minus c)) (-y) := by
      intro x y h
      rw [val_minus]
      cases h with
      | inl h => exact Or.inl ⟨neg_le h.1, by rw [h.2]⟩
      | inr h => exact Or.inr ⟨neg_le h.1, by rw [h.2]⟩
    have := negate_holds (floorAt_holds (y := (-y.1, -y.2)) hK (negate_holds hz) (flip h1) (flip h2))
    simpa only [neg_neg] using this
  · cases h

theorem add_holds {F G : Fact} {z y : R × R} (hz : Holds F z) (hy : Holds G y) :
    Holds (add F G) (z.1 + y.1, z.2 + y.2) := by
  apply loosen_holds
  refine ⟨?_, ?_⟩
  · intro lo hi e
    simp only at e
    split at e
    · rename_i a b c d hF hG
      simp only [Option.some.injEq, Prod.mk.injEq] at e
      obtain ⟨rfl, rfl⟩ := e
      rw [val_plus, val_plus]
      exact ⟨add_le (hz.1 a b hF).1 (hy.1 c d hG).1, add_le (hz.1 a b hF).2 (hy.1 c d hG).2⟩
    · cases e
  · simp only
    rw [val_plus, neg_add, neg_add, radd_add_add_comm]
    exact ⟨add_le hz.2.1 hy.2.1, add_le hz.2.2 hy.2.2⟩

/-- What `within` in `Text.lean` answers. -/
theorem within_holds {F : Fact} {z : R × R} (hz : Holds F z) {tol : Dyad} (h : atMost F.err tol = true) :
    -val tol ≤ z.1 + -z.2 ∧ z.1 + -z.2 ≤ val tol := widen (atMost_sound h) hz.2

/-- `y` is the greatest element of a list. -/
def Greatest (xs : List R) (y : R) : Prop := y ∈ xs ∧ ∀ x ∈ xs, x ≤ y

/-- The greatest of the elements in a window (MaxPool). -/
theorem max_holds {F : Fact} {zs : List (R × R)} {y : R × R} (hz : ∀ z ∈ zs, Holds F z)
    (h1 : Greatest (zs.map Prod.fst) y.1) (h2 : Greatest (zs.map Prod.snd) y.2) : Holds F y := by
  obtain ⟨z, hz1, e1⟩ := List.mem_map.mp h1.1
  obtain ⟨z', hz2, e2⟩ := List.mem_map.mp h2.1
  refine ⟨e1 ▸ (hz z hz1).1, ?_, ?_⟩
  · have := h1.2 z'.1 (List.mem_map.mpr ⟨z', hz2, rfl⟩)
    rw [← e2]
    exact le_trans (hz z' hz2).2.1 (add_le this (le_refl _))
  · have := h2.2 z.2 (List.mem_map.mpr ⟨z, hz1, rfl⟩)
    rw [← e1]
    exact le_trans (add_le (le_refl _) (neg_le this)) (hz z hz1).2.2

def total : List R → R
  | [] => 0
  | x :: xs => x + total xs

/-- The mean of the elements in a window: `n * y` is their sum. Dividing by a whole number keeps an order. -/
theorem mean_holds (cancel : ∀ (n : Nat) (a b : R), 0 < n → Reals.cast (n : Int) * a ≤ Reals.cast (n : Int) * b → a ≤ b)
    {F : Fact} {zs : List (R × R)} {y : R × R} (hz : ∀ z ∈ zs, Holds F z) (hn : 0 < zs.length)
    (h1 : Reals.cast (zs.length : Int) * y.1 = total (zs.map Prod.fst))
    (h2 : Reals.cast (zs.length : Int) * y.2 = total (zs.map Prod.snd)) : Holds F y := by
  have c1 : (Reals.cast 1 : R) = 1 := by
    have h := two_half (R := R)
    have h2 : (Reals.cast 2 : R) = Reals.cast 1 * Reals.cast 2 := by rw [← cast_mul]; rfl
    have h3 : (Reals.cast 1 : R) * (Reals.cast 2 * Reals.half) = 1 := by rw [← rmul_assoc, ← h2, h]
    rwa [h, rmul_one] at h3
  have step : ∀ (n : Nat) (t : R), Reals.cast ((n + 1 : Nat) : Int) * t = t + Reals.cast (n : Int) * t := by
    intro n t
    rw [Int.ofNat_succ, cast_add, c1, radd_mul, rone_mul, radd_comm]
  have low : ∀ (g : R × R → R) (t : R) (zs : List (R × R)), (∀ z ∈ zs, t ≤ g z) →
      Reals.cast (zs.length : Int) * t ≤ total (zs.map g) := by
    intro g t zs
    induction zs with
    | nil => intro _; simp only [List.length_nil, List.map_nil, total]; rw [show ((0 : Nat) : Int) = 0 from rfl, cast_zero, rzero_mul]; exact le_refl _
    | cons z zs ih =>
      intro h
      simp only [List.length_cons, List.map_cons, total]
      rw [step]
      exact add_le (h z (List.mem_cons_self _ _)) (ih (fun z hz => h z (List.mem_cons_of_mem _ hz)))
  have high : ∀ (g : R × R → R) (t : R) (zs : List (R × R)), (∀ z ∈ zs, g z ≤ t) →
      total (zs.map g) ≤ Reals.cast (zs.length : Int) * t := by
    intro g t zs
    induction zs with
    | nil => intro _; simp only [List.length_nil, List.map_nil, total]; rw [show ((0 : Nat) : Int) = 0 from rfl, cast_zero, rzero_mul]; exact le_refl _
    | cons z zs ih =>
      intro h
      simp only [List.length_cons, List.map_cons, total]
      rw [step]
      exact add_le (h z (List.mem_cons_self _ _)) (ih (fun z hz => h z (List.mem_cons_of_mem _ hz)))
  have diff : total (zs.map (fun z => z.1 + -z.2)) = total (zs.map Prod.fst) + -total (zs.map Prod.snd) := by
    clear hz hn h1 h2
    induction zs with
    | nil => simp only [List.map_nil, total, radd_neg]
    | cons z zs ih => simp only [List.map_cons, total, ih, neg_add, radd_add_add_comm]
  have hd : Reals.cast (zs.length : Int) * (y.1 + -y.2) = total (zs.map (fun z => z.1 + -z.2)) := by
    rw [rmul_add, rmul_neg, h1, h2, diff]
  refine ⟨?_, ?_, ?_⟩
  · intro lo hi e
    exact ⟨cancel _ _ _ hn (h1 ▸ low Prod.fst _ zs (fun z hz' => ((hz z hz').1 lo hi e).1)),
      cancel _ _ _ hn (h1 ▸ high Prod.fst _ zs (fun z hz' => ((hz z hz').1 lo hi e).2))⟩
  · exact cancel _ _ _ hn (hd ▸ low _ _ zs (fun z hz' => (hz z hz').2.1))
  · exact cancel _ _ _ hn (hd ▸ high _ _ zs (fun z hz' => (hz z hz').2.2))

end

end Nfcxx.Arith.Affine
