import Vision.Correct

/-!
Fewer and cheaper filters that compute the same: `fuse_correct`.

Two tables become one, unless arithmetic would have done for both and does not for the one; two geometric filters become
one. To bring them together a table moves past a geometric filter, to
the side where there are fewer pixels, and past a transposition, which moves to the right too. Filters that change nothing
go away.
-/

namespace Nfcxx.Vision

/-- `List.toArray` by pushes: nfcxx's frontend makes no array of `List.toArray` (it lowers `Array.mk` as a structure). -/
def arrayOf (l : List Nat) (out : Array Nat) : Array Nat :=
  match l with
  | [] => out
  | v :: vs => arrayOf vs (out.push v)

/-- `idx[l[0]], idx[l[1]], ...` -/
def through (idx l : List Nat) : List Nat := let a := arrayOf idx #[]; l.map fun i => a.getD i 0

/-- What a table costs, roughly in fifths of a millisecond for 1080p: a `Gather` is some five times the arithmetic. -/
def cost (t : List Int) : Nat :=
  (lowerPoint t).foldl (fun n c => n + match c with | .table _ => 5 | _ => 1) 0

/-- What to put in place of two filters in a row on an image of `h` by `w`. -/
def pair (h w : Nat) : Op → Op → Option (List Op)
  | .point t, .point t' =>
    let both := t.map fun v => t'.getD v.toNat 0
    if cost both ≤ cost t + cost t' then some [.point both] else none
  | .geom rows cols, .geom rows' cols' => some [.geom (through rows rows') (through cols cols')]
  | .point t, .geom rows cols =>
    if rows.length * cols.length ≤ h * w then some [.geom rows cols, .point t] else none
  | .geom rows cols, .point t =>
    if h * w < rows.length * cols.length then some [.point t, .geom rows cols] else none
  | .transpose, .transpose => some []
  | .transpose, .point t => some [.point t, .transpose]
  | .transpose, .geom rows cols => some [.geom cols rows, .transpose]
  | _, _ => none

def idle (h w : Nat) : Op → Bool
  | .point t => t = (List.range 256).map fun (v : Nat) => (v : Int)
  | .geom rows cols => rows = List.range h && cols = List.range w
  | _ => false

/-- One change, the first there is. -/
def step : Nat → Nat → List Op → Option (List Op)
  | _, _, [] => none
  | h, w, o :: os =>
    if idle h w o then some os else
    let later := match step (outH h w o) (outW h w o) os with
      | some os' => some (o :: os')
      | none => none
    match os with
    | [] => none
    | o' :: rest => match pair h w o o' with
      | some new => some (new ++ rest)
      | none => later

def fuseN : Nat → Nat → Nat → List Op → List Op
  | 0, _, _, ops => ops
  | n + 1, h, w, ops =>
    if okOps h w ops then
      match step h w ops with
      | some ops' => fuseN n h w ops'
      | none => ops
    else ops

def fuse (h w : Nat) (ops : List Op) : List Op := fuseN (2 * (ops.length + 1) * (ops.length + 1)) h w ops

/-! ### Correctness -/

theorem arrayOf_eq : ∀ (l : List Nat) (out : Array Nat), arrayOf l out = (out.toList ++ l).toArray
  | [], out => by simp [arrayOf]
  | v :: vs, out => by rw [arrayOf, arrayOf_eq vs]; simp

theorem through_length (idx l : List Nat) : (through idx l).length = l.length := by simp [through]

theorem through_getD (idx l : List Nat) (i : Nat) (hi : i < l.length) :
    (through idx l).getD i 0 = idx.getD (l.getD i 0) 0 := by
  simp [through, arrayOf_eq, List.getD_eq_getElem?_getD, List.getElem?_map, List.getElem?_eq_getElem hi, Array.getD_eq_getD_getElem?]

theorem pair_correct {x : Img} {h w : Nat} {a b : Op} {new : List Op} (hx : x.Is h w) (ha : okOp h w a = true)
    (hb : okOp (outH h w a) (outW h w a) b = true) (e : pair h w a b = some new) :
    evalOps new x = evalOp b (evalOp a x) := by
  have at_lt : ∀ {n m : Nat} {f : Nat → Nat → Int} {i j : Nat}, i < n → j < m → (img n m f).at' i j = f i j :=
    fun hi hj => ite_eq_left ⟨hi, hj⟩
  unfold pair at e
  split at e
  · next t t' =>
    simp only at e
    split at e
    · injection e with e; subst e
      simp only [okOp, Bool.and_eq_true, beq_iff_eq] at ha
      refine img_congr fun i j hi hj => ?_
      show _ = t'.getD ((img x.h x.w _).at' i j).toNat 0
      rw [at_lt hi hj]
      have := hx.byte i j
      have hl : (x.at' i j).toNat < t.length := by omega
      simp [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem hl]
    · cases e
  · next rows cols rows' cols' =>
    injection e with e; subst e
    simp only [okOp, outH, outW, Bool.and_eq_true] at hb
    simp only [evalOps, evalOp, through_length]
    refine img_congr fun i j hi hj => ?_
    rw [at_lt (getD_lt hb.1 hi) (getD_lt hb.2 hj), through_getD _ _ _ hi, through_getD _ _ _ hj]
  · next t rows cols =>
    split at e
    · injection e with e; subst e
      simp only [okOp, outH, outW, Bool.and_eq_true] at hb
      simp only [evalOps, evalOp, hx.h_eq, hx.w_eq]
      refine img_congr fun i j hi hj => ?_
      exact (congrArg (fun v : Int => t.getD v.toNat 0) (at_lt (f := fun i j => x.at' (rows.getD i 0) (cols.getD j 0)) hi hj)).trans
        (at_lt (f := fun i j => t.getD (x.at' i j).toNat 0) (getD_lt hb.1 hi) (getD_lt hb.2 hj)).symm
    · cases e
  · next rows cols t =>
    split at e
    · injection e with e; subst e
      simp only [okOp, Bool.and_eq_true] at ha
      simp only [evalOps, evalOp, hx.h_eq, hx.w_eq]
      refine img_congr fun i j hi hj => ?_
      rw [at_lt hi hj, at_lt (getD_lt ha.1 hi) (getD_lt ha.2 hj)]
    · cases e
  · injection e with e; subst e
    simp only [evalOps, evalOp]
    show x = img x.h x.w _
    rw [hx.h_eq, hx.w_eq]
    exact hx.eq.trans (img_congr fun i j hi hj => (at_lt (f := fun i j => x.at' j i) hj hi).symm)
  · next t =>
    injection e with e; subst e
    exact img_congr fun i j hi hj => (at_lt (f := fun i j => t.getD (x.at' i j).toNat 0) hj hi).trans
      (congrArg (fun v : Int => t.getD v.toNat 0) (at_lt (f := fun i j => x.at' j i) hi hj)).symm
  · next rows cols =>
    injection e with e; subst e
    simp only [okOp, outH, outW, Bool.and_eq_true] at hb
    simp only [evalOps, evalOp, hx.h_eq, hx.w_eq]
    refine img_congr fun i j hi hj => ?_
    exact (at_lt (f := fun i j => x.at' (cols.getD i 0) (rows.getD j 0)) hj hi).trans
      (at_lt (f := fun i j => x.at' j i) (getD_lt hb.1 hi) (getD_lt hb.2 hj)).symm
  · cases e

theorem idle_correct {x : Img} {h w : Nat} {o : Op} (hx : x.Is h w) (e : idle h w o = true) : evalOp o x = x := by
  refine Eq.trans ?_ hx.eq.symm
  unfold idle at e
  split at e
  · next t =>
    have e := of_decide_eq_true e
    subst e
    simp only [evalOp, hx.h_eq, hx.w_eq]
    refine img_congr fun i j _ _ => ?_
    have := hx.byte i j
    rw [getD_map_range _ _ _ _ (by omega)]; omega
  · next rows cols =>
    simp only [Bool.and_eq_true, decide_eq_true_eq] at e
    obtain ⟨rfl, rfl⟩ := e
    simp only [evalOp, List.length_range]
    exact img_congr fun i j hi hj => by rw [getD_range _ _ _ hi, getD_range _ _ _ hj]
  · cases e

theorem step_correct : ∀ {ops ops' : List Op} {x : Img} {h w : Nat}, x.Is h w → okOps h w ops = true →
    step h w ops = some ops' → evalOps ops' x = evalOps ops x
  | [], _, _, _, _, _, _, e => by cases e
  | o :: os, ops', x, h, w, hx, ok, e => by
    simp only [okOps, Bool.and_eq_true] at ok
    unfold step at e
    split at e
    · next hi => injection e with e; subst e; show _ = evalOps os (evalOp o x); rw [idle_correct hx hi]
    · simp only at e
      split at e
      · cases e
      · next o' rest =>
        simp only [okOps, Bool.and_eq_true] at ok
        split at e
        · next new hp =>
          injection e with e; subst e
          rw [evalOps_append, pair_correct hx ok.1 ok.2.1 hp]; rfl
        · split at e
          · next os' hs =>
            injection e with e; subst e
            show evalOps os' (evalOp o x) = evalOps (o' :: rest) (evalOp o x)
            exact step_correct (evalOp_is hx ok.1) (by simp only [okOps, Bool.and_eq_true]; exact ok.2) hs
          · cases e

theorem fuseN_correct : ∀ (n : Nat) {ops : List Op} {x : Img} {h w : Nat}, x.Is h w →
    evalOps (fuseN n h w ops) x = evalOps ops x
  | 0, _, _, _, _, _ => rfl
  | n + 1, ops, x, h, w, hx => by
    unfold fuseN
    split
    · next ok =>
      split
      · next ops' hs => rw [fuseN_correct n hx, step_correct hx ok hs]
      · rfl
    · rfl

/-- The fused filters compute what the filters did, on every image of the size. -/
theorem fuse_correct {ops : List Op} {x : Img} {h w : Nat} (hx : x.Is h w) :
    evalOps (fuse h w ops) x = evalOps ops x := fuseN_correct _ hx

/-- From filters to nodes, for images of `h` by `w`: what the library answers. -/
def compile (h w : Nat) (ops : List Op) : Option (List Node) := if okOps h w ops then lower h w (fuse h w ops) else none

/-- The nodes compute the filters. -/
theorem compile_correct (rt : Bool) {ops : List Op} {x : Img} {h w : Nat} {ns : List Node} (hx : x.Is h w)
    (e : compile h w ops = some ns) : ∃ env, run rt ns [x.ten] = (evalOps ops x).ten :: env := by
  unfold compile at e
  split at e
  · rw [← fuse_correct hx]; exact lower_correct rt hx e
  · cases e

/-- The filters as calls, one after the other, each of its own nodes on the result of the one before: a graph of custom
operators whose function bodies are what `compile` answers for each alone. -/
def calls (rt : Bool) : Nat → Nat → List Op → Ten → Option Ten
  | _, _, [], X => some X
  | h, w, o :: os, X => match compile h w [o] with
    | some ns => calls rt (outH h w o) (outW h w o) os ((run rt ns [X]).getD 0 none')
    | none => none

/-- The calls compute the filters too, and so the same as the fused nodes of `compile` for the whole list. -/
theorem calls_correct (rt : Bool) : ∀ {ops : List Op} {x : Img} {h w : Nat} {Y : Ten}, x.Is h w →
    calls rt h w ops x.ten = some Y → Y = (evalOps ops x).ten
  | [], _, _, _, _, _, e => by injection e with e; exact e.symm
  | o :: os, x, h, w, Y, hx, e => by
    unfold calls at e
    split at e
    · next ns hn =>
      obtain ⟨env, he⟩ := compile_correct rt hx hn
      rw [he] at e
      have ok : okOp h w o = true := by
        unfold compile at hn
        split at hn
        · next ok => simp only [okOps, Bool.and_eq_true] at ok; exact ok.1
        · cases hn
      show Y = (evalOps os (evalOp o x)).ten
      exact calls_correct rt (evalOp_is hx ok) e
    · cases e

end Nfcxx.Vision
