/-!
The accumulator of an integer matrix product or convolution: `b + Σ w_k * d_k`, with `w` the weights of one output
channel (their zero point already taken off), `d` the activations less their zero point, and `b` the bias. It is kept in
a machine word of 32 bits that wraps around.

- `machine_eq`: wrapping after every term gives the exact sum wrapped once, so only the final value matters;
- `range_sound`, `range_attained`: for activations between `lo` and `hi`, the sum lies in `accRange`, and both ends are
  reached. The range is computed from the sum `P` of the positive weights and the sum `N` of the others, negated;
- `noWrap_iff`: `noWrap` is true exactly when no activation makes the machine's answer differ from the exact sum;
- `padded_sound`, `padded_max_attained`, `padded_min_attained`: the same where a term may be missing (a convolution's
  window over the padding);
- `dynamic_sound`, `dynamic_attained`: the same where the zero point is chosen at run time, one for all activations;
- `maxDepth_safe`, `maxDepth_tight`: the longest sum that cannot wrap whatever the weights and activations are.

All of it for sums of any length and any integers.
-/

namespace Nfcxx.Arith

def dot : List Int → List Int → Int
  | w :: ws, d :: ds => w * d + dot ws ds
  | _, _ => 0

/-- The sum of the positive weights. -/
def posSum : List Int → Int
  | [] => 0
  | w :: ws => (if 0 < w then w else 0) + posSum ws

/-- Minus the sum of the negative weights. -/
def negSum : List Int → Int
  | [] => 0
  | w :: ws => (if 0 < w then 0 else -w) + negSum ws

/-- As many activations as weights, each in `[lo, hi]`. -/
def InBox (lo hi : Int) (ws ds : List Int) : Prop := ds.length = ws.length ∧ ∀ d ∈ ds, lo ≤ d ∧ d ≤ hi

theorem inBox_cons {lo hi w d : Int} {ws ds : List Int} (h : InBox lo hi (w :: ws) (d :: ds)) :
    (lo ≤ d ∧ d ≤ hi) ∧ InBox lo hi ws ds :=
  ⟨h.2 d (List.mem_cons_self _ _), by simpa using h.1, fun x hx => h.2 x (List.mem_cons_of_mem _ hx)⟩

/-! ### The machine word -/

def int32Min : Int := -2147483648
def int32Max : Int := 2147483647

def wrap32 (x : Int) : Int := (x + 2147483648) % 4294967296 - 2147483648

theorem wrap32_add (x y : Int) : wrap32 (wrap32 x + y) = wrap32 (x + y) := by unfold wrap32; omega

theorem wrap32_eq_iff (x : Int) : wrap32 x = x ↔ int32Min ≤ x ∧ x ≤ int32Max := by
  unfold wrap32 int32Min int32Max; omega

/-- What the machine computes: a multiply and a wrapping add for each term. -/
def machine : Int → List Int → List Int → Int
  | acc, w :: ws, d :: ds => machine (wrap32 (acc + w * d)) ws ds
  | acc, _, _ => wrap32 acc

theorem machine_wrap : ∀ (ws ds : List Int) (acc : Int), machine acc ws ds = wrap32 (acc + dot ws ds)
  | [], ds, acc => by simp [machine, dot]
  | w :: ws, [], acc => by simp [machine, dot]
  | w :: ws, d :: ds, acc => by
    simp only [machine, machine_wrap ws ds, dot, wrap32_add, Int.add_assoc]

theorem machine_eq (b : Int) (ws ds : List Int) :
    machine b ws ds = b + dot ws ds ↔ int32Min ≤ b + dot ws ds ∧ b + dot ws ds ≤ int32Max := by
  rw [machine_wrap, wrap32_eq_iff]

/-! ### The range -/

/-- The least and greatest value of `b + Σ w_k * d_k` with every `d_k` in `[lo, hi]`. -/
def accRange (P N lo hi b : Int) : Int × Int := (b + P * lo - N * hi, b + P * hi - N * lo)

theorem mul_bounds {w d lo hi : Int} (h : lo ≤ d ∧ d ≤ hi) :
    (if 0 < w then w else 0) * lo - (if 0 < w then 0 else -w) * hi ≤ w * d ∧
      w * d ≤ (if 0 < w then w else 0) * hi - (if 0 < w then 0 else -w) * lo := by
  split
  · next hw =>
    have h1 := Int.mul_le_mul_of_nonneg_left h.1 (Int.le_of_lt hw)
    have h2 := Int.mul_le_mul_of_nonneg_left h.2 (Int.le_of_lt hw)
    simp only [Int.zero_mul]; omega
  · next hw =>
    have h1 := Int.mul_le_mul_of_nonneg_left h.1 (show 0 ≤ -w by omega)
    have h2 := Int.mul_le_mul_of_nonneg_left h.2 (show 0 ≤ -w by omega)
    simp only [Int.zero_mul, Int.neg_mul] at *; omega

theorem range_sound (lo hi b : Int) : ∀ ws ds, InBox lo hi ws ds →
    (accRange (posSum ws) (negSum ws) lo hi b).1 ≤ b + dot ws ds ∧
      b + dot ws ds ≤ (accRange (posSum ws) (negSum ws) lo hi b).2
  | [], ds, _ => by simp [accRange, posSum, negSum, dot]
  | w :: ws, [], h => by have := h.1; simp at this
  | w :: ws, d :: ds, h => by
    have hc := inBox_cons h
    have h1 := mul_bounds (w := w) hc.1
    have ih := range_sound lo hi b ws ds hc.2
    simp only [accRange, posSum, negSum, dot, Int.add_mul] at *
    omega

/-- The activations that reach the greatest sum. For the least, `lo` and `hi` change places. -/
def vertex (lo hi : Int) (ws : List Int) : List Int := ws.map (fun w => if 0 < w then hi else lo)

theorem vertex_inBox {lo hi : Int} (h : lo ≤ hi) (ws : List Int) : InBox lo hi ws (vertex lo hi ws) := by
  refine ⟨by simp [vertex], fun d hd => ?_⟩
  simp only [vertex, List.mem_map] at hd
  obtain ⟨w, _, hw⟩ := hd
  split at hw <;> omega

theorem vertex_inBox' {lo hi : Int} (h : lo ≤ hi) (ws : List Int) : InBox lo hi ws (vertex hi lo ws) := by
  refine ⟨by simp [vertex], fun d hd => ?_⟩
  simp only [vertex, List.mem_map] at hd
  obtain ⟨w, _, hw⟩ := hd
  split at hw <;> omega

theorem dot_vertex (lo hi : Int) : ∀ ws, dot ws (vertex lo hi ws) = posSum ws * hi - negSum ws * lo
  | [] => by simp [dot, vertex, posSum, negSum]
  | w :: ws => by
    have ih := dot_vertex lo hi ws
    simp only [vertex, List.map_cons, dot, posSum, negSum] at *
    split
    · simp only [Int.add_mul, Int.zero_mul]; omega
    · simp only [Int.add_mul, Int.zero_mul, Int.neg_mul]; omega

theorem range_attained {lo hi : Int} (h : lo ≤ hi) (b : Int) (ws : List Int) :
    (∃ ds, InBox lo hi ws ds ∧ b + dot ws ds = (accRange (posSum ws) (negSum ws) lo hi b).1) ∧
      (∃ ds, InBox lo hi ws ds ∧ b + dot ws ds = (accRange (posSum ws) (negSum ws) lo hi b).2) :=
  ⟨⟨_, vertex_inBox' h ws, by rw [dot_vertex]; simp only [accRange]; omega⟩,
   ⟨_, vertex_inBox h ws, by rw [dot_vertex]; simp only [accRange]; omega⟩⟩

/-- Whether a range fits the machine word. -/
def fits (r : Int × Int) : Bool := decide (int32Min ≤ r.1) && decide (r.2 ≤ int32Max)

def noWrap (P N lo hi b : Int) : Bool := fits (accRange P N lo hi b)

/-- `noWrap` decides the question: true exactly when the machine is right for every activation in the box. -/
theorem noWrap_iff {lo hi : Int} (h : lo ≤ hi) (b : Int) (ws : List Int) :
    noWrap (posSum ws) (negSum ws) lo hi b = true ↔
      ∀ ds, InBox lo hi ws ds → machine b ws ds = b + dot ws ds := by
  simp only [noWrap, fits, Bool.and_eq_true, decide_eq_true_eq, machine_eq]
  constructor
  · intro hr ds hd
    have := range_sound lo hi b ws ds hd
    omega
  · intro hall
    obtain ⟨⟨d1, hb1, h1⟩, ⟨d2, hb2, h2⟩⟩ := range_attained h b ws
    have := hall d1 hb1
    have := hall d2 hb2
    omega

/-! ### Terms that may be missing -/

theorem posSum_nonneg : ∀ ws, 0 ≤ posSum ws
  | [] => Int.le_refl 0
  | w :: ws => by have := posSum_nonneg ws; simp only [posSum]; split <;> omega

theorem negSum_nonneg : ∀ ws, 0 ≤ negSum ws
  | [] => Int.le_refl 0
  | w :: ws => by have := negSum_nonneg ws; simp only [negSum]; split <;> omega

/-- A window over the padding of a convolution: each activation is in `[lo, hi]`, or 0 where the padding is. -/
def InBoxOrPad (lo hi : Int) (ws ds : List Int) : Prop :=
  ds.length = ws.length ∧ ∀ d ∈ ds, d = 0 ∨ (lo ≤ d ∧ d ≤ hi)

def least (a b : Int) : Int := if a ≤ b then a else b
def greatest (a b : Int) : Int := if a ≤ b then b else a

def paddedRange (P N lo hi b : Int) : Int × Int := accRange P N (least lo 0) (greatest hi 0) b

theorem padded_sound (lo hi b : Int) (ws ds : List Int) (h : InBoxOrPad lo hi ws ds) :
    (paddedRange (posSum ws) (negSum ws) lo hi b).1 ≤ b + dot ws ds ∧
      b + dot ws ds ≤ (paddedRange (posSum ws) (negSum ws) lo hi b).2 := by
  apply range_sound
  refine ⟨h.1, fun d hd => ?_⟩
  unfold least greatest
  rcases h.2 d hd with h0 | h1 <;> split <;> split <;> omega

/-- Whether the least (greatest) value of `paddedRange` is reached by a window that lies inside. -/
def minAttained (P N lo hi : Int) : Bool := (decide (P = 0) || decide (lo ≤ 0)) && (decide (N = 0) || decide (0 ≤ hi))
def maxAttained (P N lo hi : Int) : Bool := (decide (P = 0) || decide (0 ≤ hi)) && (decide (N = 0) || decide (lo ≤ 0))

theorem padded_min_attained {lo hi : Int} (h : lo ≤ hi) (b : Int) (ws : List Int)
    (ha : minAttained (posSum ws) (negSum ws) lo hi = true) :
    ∃ ds, InBox lo hi ws ds ∧ b + dot ws ds = (paddedRange (posSum ws) (negSum ws) lo hi b).1 := by
  obtain ⟨⟨ds, hb, hd⟩, _⟩ := range_attained h b ws
  refine ⟨ds, hb, ?_⟩
  simp only [minAttained, Bool.and_eq_true, Bool.or_eq_true, decide_eq_true_eq] at ha
  rw [hd]
  simp only [paddedRange, accRange]
  have h1 : posSum ws * least lo 0 = posSum ws * lo := by
    rcases ha.1 with h0 | h0
    · simp [h0]
    · rw [show least lo 0 = lo by unfold least; split <;> omega]
  have h2 : negSum ws * greatest hi 0 = negSum ws * hi := by
    rcases ha.2 with h0 | h0
    · simp [h0]
    · rw [show greatest hi 0 = hi by unfold greatest; split <;> omega]
  rw [h1, h2]

theorem padded_max_attained {lo hi : Int} (h : lo ≤ hi) (b : Int) (ws : List Int)
    (ha : maxAttained (posSum ws) (negSum ws) lo hi = true) :
    ∃ ds, InBox lo hi ws ds ∧ b + dot ws ds = (paddedRange (posSum ws) (negSum ws) lo hi b).2 := by
  obtain ⟨_, ⟨ds, hb, hd⟩⟩ := range_attained h b ws
  refine ⟨ds, hb, ?_⟩
  simp only [maxAttained, Bool.and_eq_true, Bool.or_eq_true, decide_eq_true_eq] at ha
  rw [hd]
  simp only [paddedRange, accRange]
  have h1 : posSum ws * greatest hi 0 = posSum ws * hi := by
    rcases ha.1 with h0 | h0
    · simp [h0]
    · rw [show greatest hi 0 = hi by unfold greatest; split <;> omega]
  have h2 : negSum ws * least lo 0 = negSum ws * lo := by
    rcases ha.2 with h0 | h0
    · simp [h0]
    · rw [show least lo 0 = lo by unfold least; split <;> omega]
  rw [h1, h2]

/-! ### A zero point chosen at run time -/

/-- Codes from 0 to `top`, less a zero point `z` between `zl` and `zh`, the same for all of them: the least and the
greatest sum, and a zero point that gives each. -/
def dynamicRange (P N top zl zh b : Int) : (Int × Int) × (Int × Int) :=
  let a := accRange P N (0 - zl) (top - zl) b
  let c := accRange P N (0 - zh) (top - zh) b
  (if a.1 ≤ c.1 then (a.1, zl) else (c.1, zh), if a.2 ≤ c.2 then (c.2, zh) else (a.2, zl))

theorem accRange_shift (P N top z b : Int) :
    accRange P N (0 - z) (top - z) b = (b - N * top - (P - N) * z, b + P * top - (P - N) * z) := by
  simp only [accRange, Int.mul_sub, Int.sub_mul, Int.mul_zero]
  exact Prod.ext (by simp only; omega) (by simp only; omega)

/-- A linear function on an interval lies between its values at the ends. -/
theorem linear_between (k : Int) {zl zh z : Int} (h : zl ≤ z ∧ z ≤ zh) :
    (k * zl ≤ k * z ∧ k * z ≤ k * zh) ∨ (k * zh ≤ k * z ∧ k * z ≤ k * zl) := by
  rcases Int.le_total 0 k with hk | hk
  · exact .inl ⟨Int.mul_le_mul_of_nonneg_left h.1 hk, Int.mul_le_mul_of_nonneg_left h.2 hk⟩
  · have h1 := Int.mul_le_mul_of_nonneg_left h.1 (show 0 ≤ -k by omega)
    have h2 := Int.mul_le_mul_of_nonneg_left h.2 (show 0 ≤ -k by omega)
    simp only [Int.neg_mul] at h1 h2
    exact .inr (by omega)

theorem dynamic_sound (top zl zh z b : Int) (ws ds : List Int) (hz : zl ≤ z ∧ z ≤ zh)
    (h : InBox (0 - z) (top - z) ws ds) :
    (dynamicRange (posSum ws) (negSum ws) top zl zh b).1.1 ≤ b + dot ws ds ∧
      b + dot ws ds ≤ (dynamicRange (posSum ws) (negSum ws) top zl zh b).2.1 := by
  have hr := range_sound (0 - z) (top - z) b ws ds h
  have hl := linear_between (posSum ws - negSum ws) hz
  rw [accRange_shift] at hr
  simp only [dynamicRange, accRange_shift]
  simp only at hr
  constructor
  · split <;> simp only <;> omega
  · split <;> simp only <;> omega

theorem dynamic_attained {top zl zh : Int} (ht : 0 ≤ top) (b : Int) (ws : List Int) :
    let r := dynamicRange (posSum ws) (negSum ws) top zl zh b
    (∃ ds, InBox (0 - r.1.2) (top - r.1.2) ws ds ∧ b + dot ws ds = r.1.1) ∧
      (∃ ds, InBox (0 - r.2.2) (top - r.2.2) ws ds ∧ b + dot ws ds = r.2.1) := by
  have h1 := range_attained (show 0 - zl ≤ top - zl by omega) b ws
  have h2 := range_attained (show 0 - zh ≤ top - zh by omega) b ws
  simp only [dynamicRange]
  constructor
  · split
    · exact h1.1
    · exact h2.1
  · split
    · exact h2.2
    · exact h1.2

/-! ### How long a sum may be -/

/-- The longest sum that stays in the machine word when `|w_k| ≤ W` and `|d_k| ≤ D`. -/
def maxDepth (W D : Int) : Int := int32Max / (W * D)

def Bounded (W : Int) (xs : List Int) : Prop := ∀ x ∈ xs, -W ≤ x ∧ x ≤ W

theorem mul_abs_bound {w d W D : Int} (hw : -W ≤ w ∧ w ≤ W) (hd : -D ≤ d ∧ d ≤ D) :
    -(W * D) ≤ w * d ∧ w * d ≤ W * D := by
  have hD : 0 ≤ D := by omega
  rcases Int.le_total 0 w with h | h
  · have h1 := Int.mul_le_mul_of_nonneg_left hd.1 h
    have h2 := Int.mul_le_mul_of_nonneg_left hd.2 h
    have h3 := Int.mul_le_mul_of_nonneg_right hw.2 hD
    simp only [Int.mul_neg] at h1
    omega
  · have h1 := Int.mul_le_mul_of_nonneg_left hd.1 (show 0 ≤ -w by omega)
    have h2 := Int.mul_le_mul_of_nonneg_left hd.2 (show 0 ≤ -w by omega)
    have h3 := Int.mul_le_mul_of_nonneg_right (show -w ≤ W by omega) hD
    simp only [Int.mul_neg, Int.neg_mul] at h1 h2 h3
    omega

theorem dot_bound {W D : Int} : ∀ ws ds, ds.length = ws.length → Bounded W ws → Bounded D ds →
    -(ws.length * (W * D)) ≤ dot ws ds ∧ dot ws ds ≤ ws.length * (W * D)
  | [], ds, _, _, _ => by simp [dot]
  | w :: ws, [], h, _, _ => by simp at h
  | w :: ws, d :: ds, h, hw, hd => by
    have ih := dot_bound ws ds (by simpa using h) (fun x hx => hw x (List.mem_cons_of_mem _ hx))
      (fun x hx => hd x (List.mem_cons_of_mem _ hx))
    have h1 := mul_abs_bound (hw w (List.mem_cons_self _ _)) (hd d (List.mem_cons_self _ _))
    have h2 : ((w :: ws).length : Int) * (W * D) = ws.length * (W * D) + W * D := by
      simp only [List.length_cons, Int.ofNat_add, Int.add_mul]
      simp
    simp only [dot]
    omega

theorem maxDepth_safe {W D : Int} (hW : 0 < W) (hD : 0 < D) (ws ds : List Int) (hl : ds.length = ws.length)
    (hw : Bounded W ws) (hd : Bounded D ds) (hk : (ws.length : Int) ≤ maxDepth W D) :
    machine 0 ws ds = dot ws ds := by
  have hb := dot_bound ws ds hl hw hd
  have hWD : 0 < W * D := Int.mul_pos hW hD
  have h1 := Int.mul_le_mul_of_nonneg_right hk (Int.le_of_lt hWD)
  have h2 : int32Max / (W * D) * (W * D) ≤ int32Max := Int.ediv_mul_le _ (by omega)
  have := (machine_eq 0 ws ds).2 (by unfold maxDepth at h1; unfold int32Min; unfold int32Max at *; omega)
  simpa using this

theorem dot_replicate (W D : Int) : ∀ k, dot (List.replicate k W) (List.replicate k D) = k * (W * D)
  | 0 => by simp [dot]
  | k + 1 => by
    simp only [List.replicate_succ, dot, dot_replicate W D k, Int.ofNat_add, Int.add_mul]
    simp only [Int.ofNat_one, Int.one_mul]; omega

theorem maxDepth_tight {W D : Int} (hW : 0 < W) (hD : 0 < D) (k : Nat) (hk : maxDepth W D < k) :
    machine 0 (List.replicate k W) (List.replicate k D) ≠ dot (List.replicate k W) (List.replicate k D) := by
  have hWD : 0 < W * D := Int.mul_pos hW hD
  have h1 : int32Max < k * (W * D) := (Int.ediv_lt_iff_lt_mul hWD).1 hk
  intro h
  have := (machine_eq 0 (List.replicate k W) (List.replicate k D)).1 (by simpa using h)
  rw [dot_replicate] at this
  omega

/-- The bound onnxsim's dynamic quantization uses: weights within ±127, activations less their zero point within
±255. -/
theorem maxDepth_u8s8 : maxDepth 127 255 = 66311 := by decide

end Nfcxx.Arith
