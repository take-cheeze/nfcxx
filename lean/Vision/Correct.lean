import Vision.Lower

/-!
`lower_correct`: on an 8-bit image of the size it was given, the nodes `lower` answers compute the filters.
-/

namespace Nfcxx.Vision

open Nfcxx.Arith.Requant (rnd fl)

/-! ### Lists -/

theorem getD_map_range {α : Type} (f : Nat → α) (n i : Nat) (d : α) (h : i < n) :
    ((List.range n).map f).getD i d = f i := by
  simp [List.getD_eq_getElem?_getD, List.getElem?_map, List.getElem?_range h]

theorem getD_range (n i d : Nat) (h : i < n) : (List.range n).getD i d = i := by
  simp [List.getD_eq_getElem?_getD, List.getElem?_range h]

theorem getD_lt {l : List Nat} {h i : Nat} (hl : l.all (fun v => decide (v < h)) = true) (hi : i < l.length) :
    l.getD i 0 < h := by
  rw [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem hi]
  simpa using List.all_eq_true.mp hl _ (List.getElem_mem hi)

/-! ### Images as tensors -/

theorem img_ten (h w : Nat) (f : Nat → Nat → Int) : (img h w f).ten = ten 1 1 h w fun _ _ i j => f i j :=
  ten_congr fun _ _ _ _ _ _ hi hj => ite_eq_left ⟨hi, hj⟩

/-- `ns` takes the tensor `X` to the tensor `Y`, whatever came before. -/
def Takes (rt : Bool) (ns : List Node) (X Y : Ten) : Prop := ∀ env, ∃ env', run rt ns (X :: env) = Y :: env'

theorem Takes.nil (rt : Bool) (X : Ten) : Takes rt [] X X := fun env => ⟨env, rfl⟩

theorem Takes.append {rt : Bool} {a b : List Node} {X Y Z : Ten} (h1 : Takes rt a X Y) (h2 : Takes rt b Y Z) :
    Takes rt (a ++ b) X Z := fun env => by
  obtain ⟨e1, h1⟩ := h1 env
  obtain ⟨e2, h2⟩ := h2 e1
  exact ⟨e2, by rw [run_append, h1, h2]⟩

theorem Takes.one {rt : Bool} {n : Node} {X Y : Ten} (h : ∀ env, evalNode rt (X :: env) n = Y) : Takes rt [n] X Y :=
  fun env => ⟨X :: env, by simp [run, h]⟩

theorem Takes.cons {rt : Bool} {n : Node} {ns : List Node} {X Y Z : Ten} (h1 : ∀ env, evalNode rt (X :: env) n = Y)
    (h2 : Takes rt ns Y Z) : Takes rt (n :: ns) X Z := (Takes.one h1).append h2

theorem back_zero (X : Ten) (env : List Ten) : back (X :: env) 0 = X := rfl

/-! ### Tables -/

theorem checkCodes_spec {t : List Int} {cs : List Code} (h : checkCodes t cs = true) (v : Int) (h0 : 0 ≤ v) (h1 : v ≤ 255) :
    evalCodes cs v = t.getD v.toNat 0 := by
  unfold checkCodes at h
  rw [Bool.and_eq_true] at h
  simpa using allFrom_spec h.2 v h0 (by omega)

theorem lowerPoint_spec (t : List Int) (v : Int) (h0 : 0 ≤ v) (h1 : v ≤ 255) :
    evalCodes (lowerPoint t) v = t.getD v.toNat 0 := by
  have tab : evalCodes [.table t] v = t.getD v.toNat 0 := rfl
  unfold lowerPoint
  split
  · next cs h => exact checkCodes_spec (List.find?_some h) v h0 h1
  · split
    · split
      · next h => exact checkCodes_spec h v h0 h1
      · exact tab
    · split
      · split
        · next h => exact checkCodes_spec h v h0 h1
        · exact tab
      · exact tab

theorem codes_takes (rt : Bool) (d0 d1 d2 d3 : Nat) : ∀ (cs : List Code) (f : Nat → Nat → Nat → Nat → Int),
    Takes rt (cs.map .point) (ten d0 d1 d2 d3 f) (ten d0 d1 d2 d3 fun a b i j => evalCodes cs (f a b i j))
  | [], _ => Takes.nil rt _
  | c :: cs, f => Takes.cons (Y := ten d0 d1 d2 d3 fun a b i j => c.eval (f a b i j))
      (fun _ => ten_congr fun _ _ _ _ ha hb hi hj => congrArg c.eval (ten_at ha hb hi hj))
      (codes_takes rt d0 d1 d2 d3 cs _)

/-! ### Geometry -/

theorem runOf_spec {idx : List Nat} {s i : Nat} (h : runOf idx = some s) (hi : i < idx.length) : idx.getD i 0 = s + i := by
  unfold runOf at h
  simp only at h
  split at h
  · next e =>
    injection h with h
    rw [h] at e
    rw [e, getD_map_range _ _ _ _ hi]
  · cases h

theorem rows_takes {rt : Bool} {h w : Nat} {rows : List Nat} (f : Nat → Nat → Nat → Nat → Int)
    (ok : rows.all (fun i => decide (i < h)) = true) :
    Takes rt (lowerRows h rows) (ten 1 1 h w f) (ten 1 1 rows.length w fun a b i j => f a b (rows.getD i 0) j) := by
  unfold lowerRows
  split
  · next e =>
    subst e
    rw [List.length_range]
    rw [show ten 1 1 h w (fun a b i j => f a b ((List.range h).getD i 0) j) = ten 1 1 h w f from
      ten_congr fun a b i j _ _ hi _ => by rw [getD_range _ _ _ hi]]
    exact Takes.nil rt _
  · split
    · next s hs =>
      refine Takes.one fun env => ten_congr fun a b i j ha hb hi hj => ?_
      have := getD_lt ok hi
      rw [runOf_spec hs hi] at this ⊢
      exact ten_at ha hb this hj
    · exact Takes.one fun env => ten_congr fun a b i j ha hb hi hj => ten_at ha hb (getD_lt ok hi) hj

theorem cols_takes {rt : Bool} {h w : Nat} {cols : List Nat} (f : Nat → Nat → Nat → Nat → Int)
    (ok : cols.all (fun j => decide (j < w)) = true) :
    Takes rt (lowerCols w cols) (ten 1 1 h w f) (ten 1 1 h cols.length fun a b i j => f a b i (cols.getD j 0)) := by
  unfold lowerCols
  split
  · next e =>
    subst e
    rw [List.length_range]
    rw [show ten 1 1 h w (fun a b i j => f a b i ((List.range w).getD j 0)) = ten 1 1 h w f from
      ten_congr fun a b i j _ _ _ hj => by rw [getD_range _ _ _ hj]]
    exact Takes.nil rt _
  · split
    · next s hs =>
      refine Takes.one fun env => ten_congr fun a b i j ha hb hi hj => ?_
      have := getD_lt ok hj
      rw [runOf_spec hs hj] at this ⊢
      exact ten_at ha hb hi this
    · exact Takes.one fun env => ten_congr fun a b i j ha hb hi hj => ten_at ha hb hi (getD_lt ok hj)

/-! ### Borders -/

theorem Border.read_lt {b : Border} {n r i : Nat} (ok : b.ok n r = true) (hi : i < n + 2 * r) : b.read n r i < n := by
  have := List.all_eq_true.mp ok i (List.mem_range.mpr hi)
  simp only [Bool.and_eq_true, decide_eq_true_eq] at this
  unfold Border.read; omega

/-- Inside, a border rule reads the position itself. -/
theorem Border.read_in (b : Border) {n r i : Nat} (hi : i < n) : b.read n r (r + i) = i := by
  have e : ((r + i : Nat) : Int) - r = i := by omega
  unfold Border.read
  rw [e]
  cases b <;> simp only [Border.index]
  case wrap => rw [Int.emod_eq_of_lt (by omega) (by omega)]; omega
  all_goals (repeat' split) <;> omega

theorem halo_takes {rt : Bool} {b : Border} {d1 d2 w r : Nat} (f : Nat → Nat → Nat → Nat → Int) (ok : b.ok w r = true)
    (env : List Ten) :
    evalNode rt (ten 1 d1 d2 w f :: env) (.halo3 (haloL b w r) (haloR b w r)) =
      ten 1 d1 d2 (w + 2 * r) fun a c i j => f a c i (b.read w r j) := by
  have l1 : (haloL b w r).length = r := by simp [haloL]
  have l2 : (haloR b w r).length = r := by simp [haloR]
  simp only [evalNode, back_zero, l1, l2]
  show ten 1 d1 d2 (r + w + r) _ = _
  rw [show w + 2 * r = r + w + r by omega]
  refine ten_congr fun a c i j ha hc hi hj => ?_
  split
  · next h =>
    have hr := b.read_lt ok (show j < w + 2 * r by omega)
    rw [haloL, getD_map_range _ _ _ _ h]
    exact ten_at ha hc hi hr
  · next h =>
    show (if j < r + w then _ else _) = _
    split
    · next h' =>
      have := b.read_in (r := r) (show j - r < w by omega)
      rw [show r + (j - r) = j by omega] at this
      rw [this]
      exact ten_at ha hc hi (by omega)
    · next h' =>
      have hr := b.read_lt ok (show j < w + 2 * r by omega)
      show (ten 1 d1 d2 w f).at' a c i ((haloR b w r).getD (j - (r + w)) 0) = _
      rw [haloR, getD_map_range _ _ _ _ (by omega), show r + w + (j - (r + w)) = j by omega]
      exact ten_at ha hc hi hr

/-! ### Sums over a window -/

theorem rowSum_congr : ∀ (l : List Int) {f g : Nat → Int}, (∀ b, b < l.length → f b = g b) → rowSum l f = rowSum l g
  | [], _, _, _ => rfl
  | w :: ws, f, g, h => by
    simp only [rowSum]
    rw [h 0 (by simp), rowSum_congr ws fun b hb => h (b + 1) (by simp only [List.length_cons]; omega)]

theorem kSum_congr {n : Nat} : ∀ (k : List (List Int)) {f g : Nat → Nat → Int}, k.all (fun l => l.length == n) = true →
    (∀ a b, a < k.length → b < n → f a b = g a b) → kSum k f = kSum k g
  | [], _, _, _, _ => rfl
  | r :: rs, f, g, hk, h => by
    simp only [List.all_cons, Bool.and_eq_true, beq_iff_eq] at hk
    simp only [kSum]
    rw [rowSum_congr r fun b hb => h 0 b (by simp) (by omega),
      kSum_congr rs hk.2 fun a b ha hb => h (a + 1) b (by simp only [List.length_cons]; omega) hb]

theorem rowSum_scale (c : Int) : ∀ (l : List Int) (f : Nat → Int), rowSum (l.map (c * ·)) f = c * rowSum l f
  | [], _ => by simp [rowSum]
  | w :: ws, f => by simp only [List.map_cons, rowSum]; rw [rowSum_scale c ws, Int.mul_add, Int.mul_assoc]

theorem kSum_scale (c : Int) : ∀ (k : List (List Int)) (f : Nat → Nat → Int), kSum (scale c k) f = c * kSum k f
  | [], _ => by simp [scale, kSum]
  | r :: rs, f => by
    have := kSum_scale c rs fun a => f (a + 1)
    unfold scale at this ⊢
    simp only [List.map_cons, kSum]; rw [this, rowSum_scale, Int.mul_add]

theorem scale_len {c : Int} {n : Nat} {k : List (List Int)} (h : k.all (fun l => l.length == n) = true) :
    (scale c k).all (fun l => l.length == n) = true := by
  simpa [scale, List.all_map, Function.comp_def] using h

theorem mul_range {w v : Int} (h0 : 0 ≤ v) (h1 : v ≤ 255) :
    255 * (if 0 < w then 0 else w) ≤ w * v ∧ w * v ≤ 255 * (if 0 < w then w else 0) := by
  split
  · next h =>
    have := Int.mul_nonneg (Int.le_of_lt h) h0
    have := Int.mul_le_mul_of_nonneg_left h1 (Int.le_of_lt h)
    omega
  · next h =>
    have a := Int.mul_nonneg (show 0 ≤ -w by omega) h0
    have b := Int.mul_le_mul_of_nonneg_left h1 (show 0 ≤ -w by omega)
    rw [Int.neg_mul] at a b
    omega

theorem rowSum_range : ∀ (l : List Int) {f : Nat → Int}, (∀ b, 0 ≤ f b ∧ f b ≤ 255) →
    255 * rowNeg l ≤ rowSum l f ∧ rowSum l f ≤ 255 * rowPos l
  | [], _, _ => by simp [rowSum, rowNeg, rowPos]
  | w :: ws, f, h => by
    have h1 := rowSum_range ws fun b => h (b + 1)
    have h2 := mul_range (w := w) (h 0).1 (h 0).2
    simp only [rowSum, rowNeg, rowPos]
    omega

theorem kSum_range : ∀ (k : List (List Int)) {f : Nat → Nat → Int}, (∀ a b, 0 ≤ f a b ∧ f a b ≤ 255) →
    255 * kNeg k ≤ kSum k f ∧ kSum k f ≤ 255 * kPos k
  | [], _, _ => by simp [kSum, kNeg, kPos]
  | r :: rs, f, h => by
    have h1 := kSum_range rs fun a => h (a + 1)
    have h2 := rowSum_range r (h 0)
    simp only [kSum, kNeg, kPos]
    omega

theorem check_spec {q : Quant} {c : Int} {k : List (List Int)} {p : Post} (h : q.check c k p = true) (rt : Bool)
    {f : Nat → Nat → Int} (hf : ∀ a b, 0 ≤ f a b ∧ f a b ≤ 255) :
    q.requant rt (wrap32 (kSum q.weights f + q.bias)) = p.eval (kSum k f) := by
  unfold Quant.check at h
  simp only [Bool.and_eq_true, beq_iff_eq] at h
  have hr := kSum_range k hf
  have := allFrom_spec h.2 (kSum k f) (by omega) (by omega)
  simp only [Bool.and_eq_true, beq_iff_eq] at this
  rw [h.1, kSum_scale]
  cases rt
  · exact this.1
  · exact this.2

/-! ### Kernels -/

theorem strips_cover {h g : Nat} (hg : 0 < g) : h ≤ g * ((h + g - 1) / g) := by
  have := Nat.div_add_mod (h + g - 1) g
  have := Nat.mod_lt (h + g - 1) hg
  omega

theorem kernel_takes {rt : Bool} {x : Img} {h w r : Nat} {b : Border} {k : List (List Int)} {p : Post} {q : Quant} {c : Int}
    (hx : x.Is h w) (ok : okOp h w (.kernel b r k p) = true) (hq : q.check c k p = true) :
    Takes rt (lowerKernel h w b r q) x.ten (evalOp (.kernel b r k p) x).ten := by
  simp only [okOp, Bool.and_eq_true, beq_iff_eq] at ok
  obtain ⟨⟨⟨okh, okw⟩, kl⟩, kw⟩ := ok
  have hqw : q.weights = scale c k := by
    unfold Quant.check at hq; simp only [Bool.and_eq_true, beq_iff_eq] at hq; exact hq.1
  simp only [evalOp, img_ten, hx.h_eq, hx.w_eq]
  have hX : x.ten = ten 1 1 h w fun _ _ i j => x.at' i j := by unfold Img.ten; rw [hx.h_eq, hx.w_eq]
  rw [hX]
  unfold lowerKernel
  simp only
  generalize hg : strips h = g
  generalize hn : (h + g - 1) / g = n
  have cover : 0 < h → h ≤ g * n := fun h0 => by
    rw [← hn]; exact strips_cover (by rw [← hg]; unfold strips; split <;> omega)
  -- the strips, as one tall image
  refine Takes.cons (Y := ten 1 1 (g * (n + 2 * r)) w fun _ _ i j =>
      x.at' (inside h (b.read h r (i / (n + 2 * r) * n + i % (n + 2 * r)))) j) (fun env => ?_) ?_
  · simp only [evalNode, back_zero, stripRows, List.length_map, List.length_range]
    refine ten_congr fun a c' i j ha hc hi hj => ?_
    rw [getD_map_range _ _ _ _ hi]
    by_cases h0 : 0 < h
    · exact ten_at ha hc (by unfold inside; split <;> omega) hj
    · have : ∀ i j, x.at' i j = 0 := fun i j => by rw [hx.eq]; simp [img, show ¬ i < h by omega]
      rw [this]; simp [ten, show h = 0 by omega]
  -- as channels
  refine Takes.cons (Y := ten 1 g (n + 2 * r) w fun _ c' i j => x.at' (inside h (b.read h r (c' * n + i))) j)
    (fun env => ?_) ?_
  · simp only [evalNode, back_zero]
    refine ten_congr fun a c' i j ha hc hi hj => ?_
    have a0 : a = 0 := by omega
    subst a0
    generalize hm : n + 2 * r = m at hi ⊢
    have lt : c' * m + i < g * m := by
      have := Nat.mul_le_mul_right m (show c' + 1 ≤ g by omega)
      rw [Nat.succ_mul] at this; omega
    have e1 : (((0 * g + c') * m + i) * w + j) / w = c' * m + i := by
      rw [Nat.zero_mul, Nat.zero_add, Nat.mul_comm _ w, Nat.mul_add_div (by omega), Nat.div_eq_of_lt hj, Nat.add_zero]
    have e2 : (((0 * g + c') * m + i) * w + j) % w = j := by
      rw [Nat.zero_mul, Nat.zero_add, Nat.mul_comm _ w, Nat.mul_add_mod, Nat.mod_eq_of_lt hj]
    show (ten 1 1 (g * m) w _).at' (_ / w / (g * m) / 1) (_ / w / (g * m) % 1) (_ / w % (g * m)) (_ % w) = _
    rw [e1, e2, Nat.div_eq_of_lt lt, Nat.mod_eq_of_lt lt]
    rw [ten_at (by omega) (by omega) lt hj]
    rw [Nat.mul_comm c' m, Nat.mul_add_div (by omega), Nat.div_eq_of_lt hi, Nat.add_zero, Nat.mul_add_mod,
      Nat.mod_eq_of_lt hi]
  refine Takes.cons (fun env => halo_takes _ okw env) ?_
  -- the convolution
  let v : Nat → Nat → Int := fun i j => p.eval (kSum k fun a b' => x.at' (inside h (b.read h r (i + a))) (b.read w r (j + b')))
  refine Takes.cons (Y := ten 1 g n w fun _ c' i j => v (c' * n + i) j) (fun env => ?_) ?_
  · simp only [evalNode, back_zero]
    show ten 1 g (n + 2 * r - 2 * r) (w + 2 * r - 2 * r) _ = _
    rw [Nat.add_sub_cancel, Nat.add_sub_cancel]
    refine ten_congr fun a c' i j ha hc hi hj => ?_
    show _ = p.eval _
    rw [← check_spec hq rt (fun _ _ => hx.byte _ _)]
    congr 3
    rw [hqw]
    refine kSum_congr _ (scale_len kw) fun u t hu ht => ?_
    have hu : u < 2 * r + 1 := by simpa [scale, kl] using hu
    rw [ten_at ha hc (by omega) (by omega), Nat.add_assoc]
  -- back to one image
  refine Takes.cons (Y := ten 1 1 (g * n) w fun _ _ i j => v i j) (fun env => ?_) ?_
  · simp only [evalNode, back_zero]
    refine ten_congr fun a c' i j ha hc hi hj => ?_
    have a0 : a = 0 := by omega
    have c0 : c' = 0 := by omega
    subst a0 c0
    have n0 : 0 < n := Nat.pos_of_ne_zero fun e => by rw [e, Nat.mul_zero] at hi; omega
    have lt : i / n < g := (Nat.div_lt_iff_lt_mul n0).mpr hi
    have e1 : (((0 * 1 + 0) * (g * n) + i) * w + j) / w = i := by
      rw [show (0 * 1 + 0) * (g * n) + i = i by simp, Nat.mul_comm _ w, Nat.mul_add_div (by omega), Nat.div_eq_of_lt hj,
        Nat.add_zero]
    have e2 : (((0 * 1 + 0) * (g * n) + i) * w + j) % w = j := by
      rw [Nat.mul_comm _ w, Nat.mul_add_mod, Nat.mod_eq_of_lt hj]
    show (ten 1 g n w _).at' (_ / w / n / g) (_ / w / n % g) (_ / w % n) (_ % w) = _
    rw [e1, e2, Nat.div_eq_of_lt lt, Nat.mod_eq_of_lt lt, ten_at (by omega) lt (Nat.mod_lt _ n0) hj]
    rw [Nat.mul_comm, Nat.div_add_mod]
  refine Takes.one fun env => ?_
  simp only [evalNode, back_zero]
  refine ten_congr fun a c' i j ha hc hi hj => ?_
  have := cover (by omega)
  rw [Nat.zero_add]
  refine (ten_at ha hc (by omega) hj).trans ?_
  show p.eval _ = p.eval _
  congr 1
  refine kSum_congr k kw fun u t hu ht => ?_
  have := b.read_lt okh (show i + u < h + 2 * r by omega)
  rw [inside, ite_eq_left this]

/-! ### Windows' extremes -/

theorem ext_congr (mx : Bool) {f g : Nat → Int} : ∀ n, (∀ k, k ≤ n → f k = g k) → ext mx n f = ext mx n g
  | 0, h => h 0 (Nat.le_refl _)
  | n + 1, h => by
    unfold ext; rw [ext_congr mx n fun k hk => h k (by omega), h (n + 1) (Nat.le_refl _)]

theorem back_map_range (f : Nat → Ten) (c k : Nat) (env : List Ten) (h : k < c) :
    back ((List.range c).map f ++ env) k = f k := by
  unfold back
  rw [List.getD_eq_getElem?_getD, List.getElem?_append_left (by simpa using h)]
  simp [List.getElem?_range h]

theorem slices2_run (rt : Bool) (len : Nat) (X : Ten) : ∀ (c ref : Nat) (env : List Ten), back env ref = X →
    run rt (slices2 len c ref) env =
      (List.range c).map (fun s => ten X.d0 X.d1 len X.d3 fun a b i j => X.at' a b (s + i) j) ++ env
  | 0, _, _, _ => rfl
  | c + 1, ref, env, h => by
    unfold slices2
    show run rt (slices2 len c (ref + 1)) (_ :: env) = _
    rw [slices2_run rt len X c (ref + 1) _ (by simpa [back] using h), List.range_succ, List.map_append, List.append_assoc]
    simp only [evalNode, h]; rfl

theorem slices3_run (rt : Bool) (len : Nat) (X : Ten) : ∀ (c ref : Nat) (env : List Ten), back env ref = X →
    run rt (slices3 len c ref) env =
      (List.range c).map (fun s => ten X.d0 X.d1 X.d2 len fun a b i j => X.at' a b i (s + j)) ++ env
  | 0, _, _, _ => rfl
  | c + 1, ref, env, h => by
    unfold slices3
    show run rt (slices3 len c (ref + 1)) (_ :: env) = _
    rw [slices3_run rt len X c (ref + 1) _ (by simpa [back] using h), List.range_succ, List.map_append, List.append_assoc]
    simp only [evalNode, h]; rfl

theorem down_takes {rt mx : Bool} {h w r : Nat} (f : Nat → Nat → Nat → Nat → Int) :
    Takes rt (slices2 h (2 * r + 1) 0 ++ [.ext mx (2 * r)]) (ten 1 1 (h + 2 * r) w f)
      (ten 1 1 h w fun a b i j => ext mx (2 * r) fun s => f a b (s + i) j) := fun env => by
  rw [run_append, slices2_run rt h _ (2 * r + 1) 0 _ (back_zero _ _)]
  refine ⟨_, congrArg (· :: _) ?_⟩
  simp only [evalNode, back_map_range _ _ _ _ (show 0 < 2 * r + 1 by omega)]
  refine ten_congr fun a b i j ha hb hi hj => ext_congr mx _ fun s hs => ?_
  rw [back_map_range _ _ _ _ (show s < 2 * r + 1 by omega)]
  have : i < h := hi
  exact (ten_at ha hb hi hj).trans (ten_at ha hb (show s + i < h + 2 * r by omega) hj)

theorem across_takes {rt mx : Bool} {h w r : Nat} (f : Nat → Nat → Nat → Nat → Int) :
    Takes rt (slices3 w (2 * r + 1) 0 ++ [.ext mx (2 * r)]) (ten 1 1 h (w + 2 * r) f)
      (ten 1 1 h w fun a b i j => ext mx (2 * r) fun s => f a b i (s + j)) := fun env => by
  rw [run_append, slices3_run rt w _ (2 * r + 1) 0 _ (back_zero _ _)]
  refine ⟨_, congrArg (· :: _) ?_⟩
  simp only [evalNode, back_map_range _ _ _ _ (show 0 < 2 * r + 1 by omega)]
  refine ten_congr fun a b i j ha hb hi hj => ext_congr mx _ fun s hs => ?_
  rw [back_map_range _ _ _ _ (show s < 2 * r + 1 by omega)]
  have : j < w := hj
  exact (ten_at ha hb hi hj).trans (ten_at ha hb hi (show s + j < w + 2 * r by omega))

theorem morph_takes {rt mx : Bool} {x : Img} {h w r : Nat} {bh bw : Border} (hx : x.Is h w)
    (ok : okOp h w (.morph mx bh bw r) = true) :
    Takes rt (lowerMorph h w mx bh bw r) x.ten (evalOp (.morph mx bh bw r) x).ten := by
  simp only [okOp, Bool.and_eq_true] at ok
  simp only [evalOp, img_ten, hx.h_eq, hx.w_eq]
  have hX : x.ten = ten 1 1 h w fun _ _ i j => x.at' i j := by unfold Img.ten; rw [hx.h_eq, hx.w_eq]
  rw [hX]
  unfold lowerMorph
  refine Takes.cons (Y := ten 1 1 (h + 2 * r) w fun _ _ i j => x.at' (bh.read h r i) j) (fun env => ?_) ?_
  · simp only [evalNode, back_zero, List.length_map, List.length_range]
    refine ten_congr fun a b i j ha hb hi hj => ?_
    rw [getD_map_range _ _ _ _ hi]
    exact ten_at ha hb (bh.read_lt ok.1 hi) hj
  refine (down_takes _).append (Takes.cons (fun env => halo_takes _ ok.2 env) ?_)
  have := across_takes (rt := rt) (mx := mx) (h := h) (w := w) (r := r) fun _ _ i j =>
    ext mx (2 * r) fun s => x.at' (bh.read h r (s + i)) (bw.read w r j)
  simpa only [Nat.add_comm] using this

/-! ### All filters -/

theorem lowerOp_correct {rt : Bool} {x : Img} {h w : Nat} {o : Op} {ns : List Node} (hx : x.Is h w)
    (ok : okOp h w o = true) (e : lowerOp h w o = some ns) : Takes rt ns x.ten (evalOp o x).ten := by
  have hX : x.ten = ten 1 1 h w fun _ _ i j => x.at' i j := by unfold Img.ten; rw [hx.h_eq, hx.w_eq]
  cases o with
  | point t =>
    injection e with e; subst e
    simp only [evalOp, img_ten, hx.h_eq, hx.w_eq]
    rw [hX, show (fun (_ _ i j : Nat) => t.getD (x.at' i j).toNat 0) = fun _ _ i j => evalCodes (lowerPoint t) (x.at' i j) by
      funext _ _ i j; rw [lowerPoint_spec t _ (hx.byte i j).1 (hx.byte i j).2]]
    exact codes_takes rt 1 1 h w _ _
  | geom rows cols =>
    injection e with e; subst e
    simp only [okOp, Bool.and_eq_true] at ok
    simp only [evalOp, img_ten]
    rw [hX]
    exact (rows_takes _ ok.1).append (cols_takes _ ok.2)
  | transpose =>
    injection e with e; subst e
    simp only [evalOp, img_ten, hx.h_eq, hx.w_eq]
    rw [hX]
    exact Takes.one fun env => ten_congr fun a b i j ha hb hi hj => ten_at ha hb hj hi
  | kernel b r k p =>
    simp only [lowerOp] at e
    split at e
    · next cq hq =>
      injection e with e; subst e
      have := List.find?_some hq
      simp only [Bool.and_eq_true] at this
      exact kernel_takes hx ok this.2
    · cases e
  | morph mx bh bw r =>
    injection e with e; subst e
    exact morph_takes hx ok

/-- The nodes `lower` answers take the image, as a tensor of shape `[1, 1, h, w]`, to the filtered image: every pixel is
equal, with either way (`rt`) of computing `QLinearConv`. -/
theorem lower_correct (rt : Bool) : ∀ {ops : List Op} {x : Img} {h w : Nat} {ns : List Node}, x.Is h w →
    lower h w ops = some ns → ∃ env, run rt ns [x.ten] = (evalOps ops x).ten :: env := by
  suffices ∀ {ops : List Op} {x : Img} {h w : Nat} {ns : List Node}, x.Is h w →
      lower h w ops = some ns → Takes rt ns x.ten (evalOps ops x).ten from
    fun {_ _ _ _ _} hx e => this hx e []
  intro ops
  induction ops with
  | nil => intro x h w ns _ e; injection e with e; subst e; exact Takes.nil rt _
  | cons o os ih =>
    intro x h w ns hx e
    unfold lower at e
    split at e
    · next ok =>
      split at e
      · next a b ha hb => injection e with e; subst e; exact (lowerOp_correct hx ok ha).append (ih (evalOp_is hx ok) hb)
      · cases e
    · cases e

end Nfcxx.Vision
