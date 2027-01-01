import PathBProved.Compile

/-!
The lowering keeps the meaning: the operations `compileCode` gives for a body run to what the body evaluates to,
whatever the functions outside the fragment do (`compileCode_correct`); so does a whole function (`compileFun_correct`),
and so does a module whose functions call each other (`compileProg_correct`).
-/

namespace PathBProved

open IR (Op Ops Arms Regs)

abbrev Ext := Nat → List (Option Val) → Option Val

/-- The slots hold the variables: each variable in scope has a slot below `next` that holds its value. -/
def Inv (m : Slots) (next : Nat) (e : Src.Env) (r : Regs) : Prop :=
  ∀ x s, m.find x = some s → s < next ∧ r s = e x

theorem Inv.bind {m : Slots} {next : Nat} {e : Src.Env} {r r' : Regs} {x d n' : Nat} {v : Option Val}
    (inv : Inv m next e r) (hd : next ≤ d) (hn : d < n') (hr : ∀ s, s < next → r' s = r s) (hv : r' d = v) :
    Inv ((x, d) :: m) n' (e.set x v) r' := by
  intro y s h
  simp only [Slots.find] at h
  by_cases hy : y = x
  · simp only [hy, ite_true, Option.some.injEq] at h
    subst h
    exact ⟨hn, by simp [Src.Env.set, hy, hv]⟩
  · simp only [hy, ite_false] at h
    have ⟨h1, h2⟩ := inv y s h
    exact ⟨by omega, by simp [Src.Env.set, hy, hr s h1, h2]⟩

theorem Inv.alias {m : Slots} {next : Nat} {e : Src.Env} {r : Regs} {x y s : Nat}
    (inv : Inv m next e r) (hs : m.find y = some s) : Inv ((x, s) :: m) next (e.set x (e y)) r := by
  intro z t h
  simp only [Slots.find] at h
  by_cases hz : z = x
  · simp only [hz, ite_true, Option.some.injEq] at h
    subst h
    have ⟨h1, h2⟩ := inv y s hs
    exact ⟨h1, by simp [Src.Env.set, hz, h2]⟩
  · simp only [hz, ite_false] at h
    have ⟨h1, h2⟩ := inv z t h
    exact ⟨h1, by simp [Src.Env.set, hz, h2]⟩

theorem Inv.mono {m : Slots} {next n' : Nat} {e : Src.Env} {r r' : Regs}
    (inv : Inv m next e r) (hn : next ≤ n') (hr : ∀ s, s < next → r' s = r s) : Inv m n' e r' := by
  intro y s h
  have ⟨h1, h2⟩ := inv y s h
  exact ⟨by omega, by rw [hr s h1, h2]⟩

theorem Inv.read {m : Slots} {next : Nat} {e : Src.Env} {r : Regs} (inv : Inv m next e r) :
    ∀ (args ss : List Nat), m.findAll args = some ss → r.read ss = e.read args := by
  intro args
  induction args with
  | nil => intro ss h; simp only [Slots.findAll, Option.some.injEq] at h; subst h; rfl
  | cons a l ih =>
    intro ss h
    simp only [Slots.findAll] at h
    split at h
    · rename_i s ss' hs hss
      simp only [Option.some.injEq] at h
      subst h
      simp only [Regs.read, Src.Env.read, (inv a s hs).2, ih ss' hss]
      rfl
    · cases h

theorem Inv.readArgs {m : Slots} {next : Nat} {e : Src.Env} {r : Regs} (inv : Inv m next e r) :
    ∀ (args ss : List (Option Nat)), m.findArgs args = some ss → r.readArgs ss = e.readArgs args := by
  intro args
  induction args with
  | nil => intro ss h; simp only [Slots.findArgs, Option.some.injEq] at h; subst h; rfl
  | cons a l ih =>
    intro ss h
    cases a with
    | none =>
      simp only [Slots.findArgs] at h
      split at h
      · rename_i ss' hss
        simp only [Option.some.injEq] at h
        subst h
        simp only [Regs.readArgs, Src.Env.readArgs, ih ss' hss]
        rfl
      · cases h
    | some a =>
      simp only [Slots.findArgs] at h
      split at h
      · rename_i s ss' hs hss
        simp only [Option.some.injEq] at h
        subst h
        simp only [Regs.readArgs, Src.Env.readArgs, (inv a s hs).2, ih ss' hss]
        rfl
      · cases h

theorem set_below {r : Regs} {d s : Nat} {v : Option Val} (h : s < d) : r.set d v s = r s := by
  simp [Regs.set, Nat.ne_of_lt h]

theorem set_self {r : Regs} {d : Nat} {v : Option Val} : r.set d v d = v := by
  simp [Regs.set]

theorem compileVal_next {m m1 : Slots} {next x n1 : Nat} {v : Src.LetVal} {ops : List Op}
    (h : compileVal m next x v = some (ops, m1, n1)) : next ≤ n1 := by
  cases v with
  | neg w =>
    simp only [compileVal] at h
    split at h
    · cases h
    · split at h
      · split at h
        · simp only [Option.some.injEq, Prod.mk.injEq] at h
          omega
        · cases h
      · cases h
  | _ =>
    simp only [compileVal] at h <;> (try split at h) <;>
      first
      | (simp only [Option.some.injEq, Prod.mk.injEq] at h; omega)
      | cases h

theorem prepend_append (l1 l2 : List Op) (k : Ops) :
    Ops.prepend (l1 ++ l2) k = Ops.prepend l1 (Ops.prepend l2 k) := by
  induction l1 with
  | nil => rfl
  | cons o l ih => simp [Ops.prepend, ih]

/-- A `let`: when its value can be computed, its operations leave the slots holding the variables with the new one
bound; when it cannot, they are stuck. -/
theorem compileVal_correct_base (ext : Ext) (prim : Prim) {m m1 : Slots} {next x n1 : Nat} {v : Src.LetVal}
    {ops : List Op} {e : Src.Env} {r : Regs}
    (h : compileVal m next x v = some (ops, m1, n1)) (inv : Inv m next e r) (hb : v.isNeg = false) :
    match v.eval ext prim e with
    | some val => ∃ r', Inv m1 n1 (e.set x val) r' ∧ (∀ s, s < next → r' s = r s) ∧ ∀ k L, (Ops.prepend ops k).exec ext prim L r = k.exec ext prim L r'
    | none => ∀ k L, (Ops.prepend ops k).exec ext prim L r = none := by
  have fresh : ∀ (val : Val), Inv ((x, next) :: m) (next + 1) (e.set x (some val)) (r.set next (some val)) :=
    fun val => inv.bind (Nat.le_refl _) (Nat.lt_succ_self _) (fun s hs => set_below hs) set_self
  cases v with
  | lit n =>
    simp only [compileVal, Option.some.injEq, Prod.mk.injEq] at h
    obtain ⟨rfl, rfl, rfl⟩ := h
    exact ⟨_, fresh _, fun s hs => set_below hs, fun k L => by simp [Ops.prepend, Ops.exec]⟩
  | alias y =>
    simp only [compileVal] at h
    split at h
    · rename_i s hs
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      exact ⟨r, inv.alias hs, fun _ _ => rfl, fun k L => rfl⟩
    · cases h
  | bin op a b =>
    simp only [compileVal] at h
    split at h
    · rename_i sa sb ha hb
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have ra := (inv a sa ha).2
      have rb := (inv b sb hb).2
      simp only [Src.LetVal.eval]
      cases hx : e a with
      | none => intro k L; simp [Ops.prepend, Ops.exec, ra, hx]
      | some vx =>
        cases hy : e b with
        | none => intro k L; simp [Ops.prepend, Ops.exec, ra, rb, hx, hy]
        | some vy =>
          cases hv : op.eval vx vy with
          | none => simp only [hv]; intro k L; simp [Ops.prepend, Ops.exec, ra, rb, hx, hy, hv]
          | some val =>
            simp only [hv]
            exact ⟨_, fresh val, fun s hs => set_below hs, fun k L => by simp [Ops.prepend, Ops.exec, ra, rb, hx, hy, hv]⟩
    · cases h
  | succ a =>
    simp only [compileVal] at h
    split at h
    · rename_i sa ha
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have ⟨la, ra⟩ := inv a sa ha
      simp only [Src.LetVal.eval]
      cases hx : e a with
      | none => intro k L; simp [Ops.prepend, Ops.exec, set_below la, ra, hx]
      | some vx =>
        cases vx with
        | nat n =>
          refine ⟨(r.set next (some (.nat 1))).set (next + 1) (some (.nat (n + 1))),
            inv.bind (Nat.le_succ _) (Nat.lt_succ_self _)
              (fun s hs => by rw [set_below (Nat.lt_succ_of_lt hs), set_below hs]) set_self,
            fun s hs => by rw [set_below (Nat.lt_succ_of_lt hs), set_below hs], fun k L => ?_⟩
          simp [Ops.prepend, Ops.exec, set_below la, set_self, ra, hx, BinOp.eval, BinOp.evalNat]
        | ctor t fs => intro k L; simp [Ops.prepend, Ops.exec, set_below la, set_self, ra, hx, BinOp.eval]
        | str t => intro k L; simp [Ops.prepend, Ops.exec, set_below la, set_self, ra, hx, BinOp.eval]
        | arr t => intro k L; simp [Ops.prepend, Ops.exec, set_below la, set_self, ra, hx, BinOp.eval]
        | negSucc t => intro k L; simp [Ops.prepend, Ops.exec, set_below la, set_self, ra, hx, BinOp.eval]
        | clo f ar cs => intro k L; simp [Ops.prepend, Ops.exec, set_below la, set_self, ra, hx, BinOp.eval]
    · cases h
  | call f args =>
    simp only [compileVal] at h
    split at h
    · rename_i ss hss
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have rd := inv.readArgs args ss hss
      simp only [Src.LetVal.eval]
      cases hvs : e.readArgs args with
      | none => intro k L; simp [Ops.prepend, Ops.exec, rd, hvs]
      | some vs =>
        cases hv : ext f vs with
        | none => simp only [hv]; intro k L; simp [Ops.prepend, Ops.exec, rd, hvs, hv]
        | some v =>
          simp only [hv]
          exact ⟨_, fresh v, fun s hs => set_below hs, fun k L => by simp [Ops.prepend, Ops.exec, rd, hvs, hv]⟩
    · cases h
  | closure f arity =>
    simp only [compileVal, Option.some.injEq, Prod.mk.injEq] at h
    obtain ⟨rfl, rfl, rfl⟩ := h
    exact ⟨_, fresh _, fun s hs => set_below hs, fun k L => by simp [Ops.prepend, Ops.exec]⟩
  | pap f arity caps =>
    simp only [compileVal] at h
    split at h
    · rename_i ss hss
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have rd := inv.readArgs caps ss hss
      simp only [Src.LetVal.eval]
      cases hvs : e.readArgs caps with
      | none => intro k L; simp [Ops.prepend, Ops.exec, rd, hvs]
      | some vs => exact ⟨_, fresh _, fun s hs => set_below hs, fun k L => by simp [Ops.prepend, Ops.exec, rd, hvs]⟩
    · cases h
  | ctor tag args =>
    simp only [compileVal] at h
    split at h
    · rename_i ss hss
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have rd := inv.read args ss hss
      simp only [Src.LetVal.eval]
      cases hvs : e.read args with
      | none => intro k L; simp [Ops.prepend, Ops.exec, rd, hvs]
      | some vs => exact ⟨_, fresh _, fun s hs => set_below hs, fun k L => by simp [Ops.prepend, Ops.exec, rd, hvs]⟩
    · cases h
  | proj i y =>
    simp only [compileVal] at h
    split at h
    · rename_i s hs
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have ry := (inv y s hs).2
      simp only [Src.LetVal.eval]
      cases hy : e y with
      | none => intro k L; simp [Ops.prepend, Ops.exec, ry, hy]
      | some vy =>
        cases hf : vy.field i with
        | none => simp only [hf]; intro k L; simp [Ops.prepend, Ops.exec, ry, hy, hf]
        | some fv =>
          simp only [hf]
          exact ⟨_, fresh fv, fun s hs => set_below hs, fun k L => by simp [Ops.prepend, Ops.exec, ry, hy, hf]⟩
    · cases h
  | str str =>
    simp only [compileVal, Option.some.injEq, Prod.mk.injEq] at h
    obtain ⟨rfl, rfl, rfl⟩ := h
    exact ⟨_, fresh _, fun s hs => set_below hs, fun k L => by simp [Ops.prepend, Ops.exec]⟩
  | extern name args =>
    simp only [compileVal] at h
    split at h
    · rename_i ss hss
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have rd := inv.read args ss hss
      simp only [Src.LetVal.eval]
      cases hvs : e.read args with
      | none => intro k L; simp [Ops.prepend, Ops.exec, rd, hvs]
      | some vs =>
        cases hv : prim name vs with
        | none => simp only [hv]; intro k L; simp [Ops.prepend, Ops.exec, rd, hvs, hv]
        | some v =>
          simp only [hv]
          exact ⟨_, fresh v, fun s hs => set_below hs, fun k L => by simp [Ops.prepend, Ops.exec, rd, hvs, hv]⟩
    · cases h
  | apply f args =>
    simp only [compileVal] at h
    split at h
    · rename_i sf ss hf hss
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have rf := (inv f sf hf).2
      have rd := inv.readArgs args ss hss
      simp only [Src.LetVal.eval]
      cases hfv : e f with
      | none => intro k L; simp [Ops.prepend, Ops.exec, rf, hfv]
      | some fv =>
        cases hvs : e.readArgs args with
        | none => intro k L; simp [Ops.prepend, Ops.exec, rf, rd, hfv, hvs]
        | some vs =>
          cases hv : Val.apply ext (vs.length + 1) fv vs with
          | none => simp only [hv]; intro k L; simp [Ops.prepend, Ops.exec, rf, rd, hfv, hvs, hv]
          | some v =>
            simp only [hv]
            exact ⟨_, fresh v, fun s hs => set_below hs,
              fun k L => by simp [Ops.prepend, Ops.exec, rf, rd, hfv, hvs, hv]⟩
    · cases h
  | beqVia i a b =>
    simp only [compileVal] at h
    split at h
    · rename_i si sa sb hi ha hb
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have ri := (inv i si hi).2
      have ra := (inv a sa ha).2
      have rb := (inv b sb hb).2
      simp only [Src.LetVal.eval]
      cases hiv : e i with
      | none => intro k L; simp [Ops.prepend, Ops.exec, ri, hiv]
      | some iv =>
        cases hx : e a with
        | none => intro k L; simp [Ops.prepend, Ops.exec, ri, ra, hiv, hx]
        | some vx =>
          cases hy : e b with
          | none => intro k L; simp [Ops.prepend, Ops.exec, ri, ra, rb, hiv, hx, hy]
          | some vy =>
            cases hv : Val.beqVia ext prim iv vx vy with
            | none => simp only [hv]; intro k L; simp [Ops.prepend, Ops.exec, ri, ra, rb, hiv, hx, hy, hv]
            | some v =>
              simp only [hv]
              exact ⟨_, fresh v, fun s hs => set_below hs,
                fun k L => by simp [Ops.prepend, Ops.exec, ri, ra, rb, hiv, hx, hy, hv]⟩
    · cases h
  | unit =>
    simp only [compileVal, Option.some.injEq, Prod.mk.injEq] at h
    obtain ⟨rfl, rfl, rfl⟩ := h
    exact ⟨_, fresh _, fun s hs => set_below hs, fun k L => by simp [Ops.prepend, Ops.exec]⟩
  | isZero a =>
    simp only [compileVal] at h
    split at h
    · rename_i sa ha
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have ⟨la, ra⟩ := inv a sa ha
      simp only [Src.LetVal.eval]
      cases hx : e a with
      | none => intro k L; simp [Ops.prepend, Ops.exec, set_below la, ra, hx]
      | some vx =>
        cases hv : BinOp.eq.eval vx (.nat 0) with
        | none => simp only [hv]; intro k L; simp [Ops.prepend, Ops.exec, set_below la, set_self, ra, hx, hv]
        | some v =>
          simp only [hv]
          refine ⟨(r.set next (some (.nat 0))).set (next + 1) (some v),
            inv.bind (Nat.le_succ _) (Nat.lt_succ_self _)
              (fun s hs => by rw [set_below (Nat.lt_succ_of_lt hs), set_below hs]) set_self,
            fun s hs => by rw [set_below (Nat.lt_succ_of_lt hs), set_below hs], fun k L => ?_⟩
          simp [Ops.prepend, Ops.exec, set_below la, set_self, ra, hx, hv]
    · cases h
  | neg w => simp [Src.LetVal.isNeg] at hb
  | over f arity caps rest =>
    simp only [compileVal] at h
    split at h
    · rename_i cs rs hcs hrs
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have rc := inv.readArgs caps cs hcs
      simp only [Src.LetVal.eval]
      cases hcv : e.readArgs caps with
      | none => intro k L; simp [Ops.prepend, Ops.exec, rc, hcv]
      | some cvs =>
        have inv1 : Inv m (next + 2) e (r.set (next + 1) (some (.clo f arity cvs))) :=
          inv.mono (by omega) (fun s hs => set_below (by omega))
        have rr := inv1.readArgs rest rs hrs
        cases hrv : e.readArgs rest with
        | none => intro k L; simp [Ops.prepend, Ops.exec, rc, hcv, set_self, rr, hrv]
        | some rvs =>
          cases hv : Val.apply ext (rvs.length + 1) (.clo f arity cvs) rvs with
          | none => simp only [hv]; intro k L; simp [Ops.prepend, Ops.exec, rc, hcv, set_self, rr, hrv, hv]
          | some v =>
            simp only [hv]
            refine ⟨(r.set (next + 1) (some (.clo f arity cvs))).set next (some v), ?_, ?_, fun k L => ?_⟩
            · exact inv.bind (Nat.le_refl _) (by omega)
                (fun s hs => by rw [set_below hs, set_below (by omega)]) set_self
            · intro s hs
              rw [set_below hs, set_below (by omega)]
            · simp [Ops.prepend, Ops.exec, rc, hcv, set_self, rr, hrv, hv]
    · cases h

/-- A `let`: when its value can be computed, its operations leave the slots holding the variables with the new one
bound; when it cannot, they are stuck. -/
theorem compileVal_correct (ext : Ext) (prim : Prim) {m m1 : Slots} {next x n1 : Nat} {v : Src.LetVal}
    {ops : List Op} {e : Src.Env} {r : Regs}
    (h : compileVal m next x v = some (ops, m1, n1)) (inv : Inv m next e r) :
    match v.eval ext prim e with
    | some val => ∃ r', Inv m1 n1 (e.set x val) r' ∧ (∀ s, s < next → r' s = r s) ∧ ∀ k L, (Ops.prepend ops k).exec ext prim L r = k.exec ext prim L r'
    | none => ∀ k L, (Ops.prepend ops k).exec ext prim L r = none := by
  cases hn : v.isNeg with
  | false => exact compileVal_correct_base ext prim h inv hn
  | true =>
    cases v with
    | neg w =>
      simp only [compileVal] at h
      split at h
      · cases h
      · rename_i hw
        split at h
        · rename_i wops y s mrest nw hc
          split at h
          · rename_i hsn
            obtain ⟨rfl, rfl, rfl⟩ := hsn
            simp only [Option.some.injEq, Prod.mk.injEq] at h
            obtain ⟨rfl, rfl, rfl⟩ := h
            have hb := compileVal_correct_base ext prim hc inv (by simpa using hw)
            simp only [Src.LetVal.eval]
            cases hval : w.eval ext prim e with
            | none =>
              rw [hval] at hb
              intro k L
              rw [prepend_append]
              exact hb _ L
            | some val =>
              rw [hval] at hb
              obtain ⟨r', inv', hfr, hk⟩ := hb
              have hnx : r' s = val := by
                have := (inv' y s (by simp [Slots.find])).2
                simpa [Src.Env.set] using this
              have l1 : s < s + 1 := Nat.lt_succ_self _
              cases val with
              | none =>
                intro k L
                rw [prepend_append, hk]
                simp [Ops.prepend, Ops.exec, set_self, set_below l1, hnx]
              | some iv =>
                cases hw2 : BinOp.sub.eval (.nat 1) iv with
                | none =>
                  simp only [hw2]
                  intro k L
                  rw [prepend_append, hk]
                  simp [Ops.prepend, Ops.exec, set_self, set_below l1, hnx, hw2]
                | some wv =>
                  simp only [hw2]
                  refine ⟨(r'.set (s + 1) (some (.nat 1))).set (s + 2) (some wv), ?_, ?_, fun k L => ?_⟩
                  · exact inv.bind (by omega) (by omega)
                      (fun t ht => by rw [set_below (by omega), set_below (by omega), hfr t ht]) set_self
                  · intro t ht
                    rw [set_below (by omega), set_below (by omega), hfr t ht]
                  · rw [prepend_append, hk]
                    simp [Ops.prepend, Ops.exec, set_self, set_below l1, hnx, hw2]
          · cases h
        · cases h
    | _ => simp [Src.LetVal.isNeg] at hn

theorem bindFields_next (d : Nat) : ∀ (ps : List Nat) (j : Nat) (m : Slots) (next : Nat) (ops : List Op)
    (m' : Slots) (n' : Nat), bindFields d ps j m next = (ops, m', n') → next ≤ n' := by
  intro ps
  induction ps with
  | nil => intro j m next ops m' n' h; simp only [bindFields, Prod.mk.injEq] at h; omega
  | cons p ps ih =>
    intro j m next ops m' n' h
    simp only [bindFields] at h
    cases hrec : bindFields d ps (j + 1) ((p, next) :: m) (next + 1) with
    | mk ops0 rest =>
      cases rest with
      | mk m0 n0 =>
        rw [hrec] at h
        simp only [Prod.mk.injEq] at h
        have := ih _ _ _ _ _ _ hrec
        omega

/-- The fields of a constructor into fresh slots: when the value has them, the slots hold the variables with the
fields bound; when it has not, the operations are stuck. -/
theorem bindFields_correct (ext : Ext) (prim : Prim) (d : Nat) (v : Val) :
    ∀ (ps : List Nat) (j : Nat) (m : Slots) (next : Nat) (e : Src.Env) (r : Regs) (ops : List Op) (m' : Slots)
      (n' : Nat), bindFields d ps j m next = (ops, m', n') → Inv m next e r → d < next → r d = some v →
      match e.bindFields v ps j with
      | some e' => ∃ r', Inv m' n' e' r' ∧ (∀ s, s < next → r' s = r s) ∧
          ∀ k L, (Ops.prepend ops k).exec ext prim L r = k.exec ext prim L r'
      | none => ∀ k L, (Ops.prepend ops k).exec ext prim L r = none := by
  intro ps
  induction ps with
  | nil =>
    intro j m next e r ops m' n' h inv _ _
    simp only [bindFields, Prod.mk.injEq] at h
    obtain ⟨rfl, rfl, rfl⟩ := h
    exact ⟨r, inv, fun _ _ => rfl, fun _ _ => rfl⟩
  | cons p ps ih =>
    intro j m next e r ops m' n' h inv hd hv
    simp only [bindFields] at h
    cases hrec : bindFields d ps (j + 1) ((p, next) :: m) (next + 1) with
    | mk ops0 rest =>
      cases rest with
      | mk m0 n0 =>
        rw [hrec] at h
        simp only [Prod.mk.injEq] at h
        obtain ⟨rfl, rfl, rfl⟩ := h
        simp only [Src.Env.bindFields]
        cases hf : v.field j with
        | none => simp only; exact fun k L => by simp [Ops.prepend, Ops.exec, hv, hf]
        | some fv =>
          have inv1 : Inv ((p, next) :: m) (next + 1) (e.set p (some fv)) (r.set next (some fv)) :=
            inv.bind (Nat.le_refl _) (Nat.lt_succ_self _) (fun s hs => set_below hs) set_self
          have hrest := ih _ _ _ _ _ _ _ _ hrec inv1 (Nat.lt_succ_of_lt hd) (by rw [set_below hd]; exact hv)
          cases hb : Src.Env.bindFields (e.set p (some fv)) v ps (j + 1) with
          | none =>
            rw [hb] at hrest
            simp only [hb]
            intro k L
            simp only [Ops.prepend, Ops.exec, hv, hf]
            exact hrest k L
          | some e' =>
            rw [hb] at hrest
            simp only [hb]
            obtain ⟨r', inv', hr', hk⟩ := hrest
            refine ⟨r', inv', fun s hs => by rw [hr' s (Nat.lt_succ_of_lt hs), set_below hs], fun k L => ?_⟩
            simp only [Ops.prepend, Ops.exec, hv, hf]
            exact hk k L

theorem compileCode_next : ∀ (c : Src.Code) (scrut : Option Nat) (jm : JSlots) (m : Slots) (next : Nat)
    (out : Out) (n : Nat), compileCode c scrut jm m next = some (out, n) → next ≤ n := by
  intro c
  induction c with
  | let_ x v k ih =>
    intro scrut jm m next out n h
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · rename_i vops m1 n1 hv
        split at h
        · rename_i kops n2 hk
          simp only [Option.some.injEq, Prod.mk.injEq] at h
          have := compileVal_next hv
          have := ih _ _ _ _ _ _ hk
          omega
        · cases h
      · cases h
  | casesBool x f t ihf iht =>
    intro scrut jm m next out n h
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · split at h
        · rename_i fo n1 hf
          split at h
          · rename_i to n2 ht
            simp only [Option.some.injEq, Prod.mk.injEq] at h
            have := ihf _ _ _ _ _ _ hf
            have := iht _ _ _ _ _ _ ht
            omega
          · cases h
        · cases h
      · cases h
  | casesNat x z p s ihz ihs =>
    intro scrut jm m next out n h
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · split at h
        · rename_i zo n1 hz
          split at h
          · rename_i so n2 hs
            simp only [Option.some.injEq, Prod.mk.injEq] at h
            have := ihz _ _ _ _ _ _ hz
            have := ihs _ _ _ _ _ _ hs
            omega
          · cases h
        · cases h
      · cases h
  | cases x tagged alts ih =>
    intro scrut jm m next out n h
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · split at h
        · rename_i arms n0 ha
          have := ih _ _ _ _ _ _ ha
          cases tagged <;> simp at h <;> omega
        · rename_i arms dops n0 ha
          have := ih _ _ _ _ _ _ ha
          cases tagged <;> simp at h <;> omega
        · cases h
      · cases h
  | alt tag ps body rest ihb ihr =>
    intro scrut jm m next out n h
    cases scrut with
    | none => simp [compileCode] at h
    | some d =>
      simp only [compileCode] at h
      cases hbf : bindFields d ps 0 m next with
      | mk pops rest0 =>
        cases rest0 with
        | mk m1 n1 =>
          rw [hbf] at h
          simp only at h
          split at h
          · rename_i bops n2 hb
            split at h
            · rename_i arms dflt n3 hr
              simp only [Option.some.injEq, Prod.mk.injEq] at h
              have := ihb _ _ _ _ _ _ hb
              have := ihr _ _ _ _ _ _ hr
              have := bindFields_next _ _ _ _ _ _ _ _ hbf
              omega
            · cases h
          · cases h
  | altEnd =>
    intro scrut jm m next out n h
    cases scrut with
    | none => simp [compileCode] at h
    | some d => simp only [compileCode, Option.some.injEq, Prod.mk.injEq] at h; omega
  | altDefault k ih =>
    intro scrut jm m next out n h
    cases scrut with
    | none => simp [compileCode] at h
    | some d =>
      simp only [compileCode] at h
      split at h
      · rename_i ops n0 hk
        simp only [Option.some.injEq, Prod.mk.injEq] at h
        have := ih _ _ _ _ _ _ hk
        omega
      · cases h
  | ret x =>
    intro scrut jm m next out n h
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · simp only [Option.some.injEq, Prod.mk.injEq] at h
        omega
      · cases h
  | jp j ps body k ihb ihk =>
    intro scrut jm m next out n h
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      cases hbp : bindParams ps m next with
      | mk m1 sl =>
        rw [hbp] at h
        simp only at h
        split at h
        · rename_i kops n1 hk
          split at h
          · rename_i bops n2 hb
            simp only [Option.some.injEq, Prod.mk.injEq] at h
            have := ihk _ _ _ _ _ _ hk
            have := ihb _ _ _ _ _ _ hb
            omega
          · cases h
        · cases h
  | jmp j args =>
    intro scrut jm m next out n h
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · split at h
        · simp only [Option.some.injEq, Prod.mk.injEq] at h
          omega
        · cases h
      · cases h

/-! ## Join points -/

/-- The join points in scope: a `goto` to the label of one, from slots that are as they were below `nJ` where it
was met and hold the arguments in its parameter slots, goes on as the join point does on those arguments. -/
def JInv (jm : JSlots) (next : Nat) (r : Regs) (J : Src.Jps) (L : IR.Labels) : Prop :=
  ∀ j ps, jm.find j = some ps → ∃ f g nJ, J j = some f ∧ L j = some g ∧ nJ ≤ next ∧
    (∀ s, s < nJ → notIn s ps = true) ∧
    ∀ (r' : Regs) (vs : List Val), (∀ s, s < nJ → r' s = r s) → r'.read ps = some vs → g r' = f vs

theorem JInv.mono {jm : JSlots} {next n' : Nat} {r r' : Regs} {J : Src.Jps} {L : IR.Labels}
    (h : JInv jm next r J L) (hn : next ≤ n') (hr : ∀ s, s < next → r' s = r s) : JInv jm n' r' J L := by
  intro j ps hj
  obtain ⟨f, g, nJ, hf, hg, hle, hps, hrel⟩ := h j ps hj
  exact ⟨f, g, nJ, hf, hg, Nat.le_trans hle hn, hps, fun r2 vs h2 hread =>
    hrel r2 vs (fun s hs => by rw [h2 s hs, hr s (Nat.lt_of_lt_of_le hs hle)]) hread⟩

theorem notIn_cons {x a : Nat} {l : List Nat} (h : notIn x (a :: l) = true) : x ≠ a ∧ notIn x l = true := by
  simpa [notIn] using h

theorem bindParams_ge : ∀ (ps : List Nat) (m : Slots) (next : Nat) (m' : Slots) (sl : List Nat),
    bindParams ps m next = (m', sl) → ∀ s, s < next → notIn s sl = true := by
  intro ps
  induction ps with
  | nil => intro m next m' sl h s _; simp only [bindParams, Prod.mk.injEq] at h; rw [← h.2]; rfl
  | cons p ps ih =>
    intro m next m' sl h s hs
    simp only [bindParams] at h
    cases hrec : bindParams ps ((p, next) :: m) (next + 1) with
    | mk m0 sl0 =>
      rw [hrec] at h
      simp only [Prod.mk.injEq] at h
      rw [← h.2]
      have := ih _ _ _ _ hrec s (by omega)
      simp [notIn, this, Nat.ne_of_lt hs]

/-- The parameters of a join point: when their slots hold `vs`, the slots hold the variables with the parameters
bound to `vs`. -/
theorem bindParams_inv : ∀ (ps : List Nat) (m : Slots) (next : Nat) (e : Src.Env) (r : Regs) (vs : List Val)
    (m' : Slots) (sl : List Nat), bindParams ps m next = (m', sl) → Inv m next e r → r.read sl = some vs →
    Inv m' (next + ps.length) (e.bindAll ps vs) r := by
  intro ps
  induction ps with
  | nil =>
    intro m next e r vs m' sl h inv _
    simp only [bindParams, Prod.mk.injEq] at h
    rw [← h.1]
    exact inv
  | cons p ps ih =>
    intro m next e r vs m' sl h inv hread
    simp only [bindParams] at h
    cases hrec : bindParams ps ((p, next) :: m) (next + 1) with
    | mk m0 sl0 =>
      rw [hrec] at h
      simp only [Prod.mk.injEq] at h
      obtain ⟨rfl, rfl⟩ := h
      simp only [Regs.read] at hread
      split at hread
      · rename_i v vs' hv hvs
        simp only [Option.some.injEq] at hread
        subst hread
        have := ih _ _ (e.set p (some v)) r vs' _ _ hrec
          (inv.bind (Nat.le_refl _) (Nat.lt_succ_self _) (fun _ _ => rfl) hv) hvs
        simp only [Src.Env.bindAll, List.length_cons]
        have e1 : next + (ps.length + 1) = next + 1 + ps.length := by omega
        rw [e1]
        exact this
      · cases hread

theorem copies_notIn : ∀ (ps ss : List Nat) (r : Regs) (x : Nat), notIn x ps = true →
    Regs.copies (ps.zip ss) r x = r x := by
  intro ps
  induction ps with
  | nil => intro ss r x _; rfl
  | cons p ps ih =>
    intro ss r x h
    cases ss with
    | nil => rfl
    | cons s ss =>
      have ⟨h1, h2⟩ := notIn_cons h
      show Regs.copies (ps.zip ss) (r.set p (r s)) x = r x
      rw [ih ss _ x h2]
      simp [Regs.set, h1]

theorem read_set_notIn : ∀ (ss : List Nat) (r : Regs) (p : Nat) (v : Option Val), notIn p ss = true →
    (r.set p v).read ss = r.read ss := by
  intro ss
  induction ss with
  | nil => intro r p v _; rfl
  | cons a l ih =>
    intro r p v h
    have ⟨h1, h2⟩ := notIn_cons h
    have h3 : a ≠ p := fun h => h1 h.symm
    simp only [Regs.read, ih r p v h2]
    simp [Regs.set, h3]

/-- The copies of a jump, one after the other, leave the parameter slots holding what the argument slots held. -/
theorem copies_read : ∀ (ps ss : List Nat) (r : Regs), okCopies ps ss = true →
    (Regs.copies (ps.zip ss) r).read ps = r.read ss ∧ (ps.zip ss).map (·.2) = ss := by
  intro ps
  induction ps with
  | nil =>
    intro ss r h
    cases ss with
    | nil => exact ⟨rfl, rfl⟩
    | cons s ss => simp [okCopies] at h
  | cons p ps ih =>
    intro ss r h
    cases ss with
    | nil => simp [okCopies] at h
    | cons s ss =>
      simp only [okCopies, Bool.and_eq_true] at h
      obtain ⟨⟨⟨_, h2⟩, h3⟩, h4⟩ := h
      have ⟨i1, i2⟩ := ih ss (r.set p (r s)) h4
      refine ⟨?_, by show s :: (ps.zip ss).map (·.2) = s :: ss; rw [i2]⟩
      show (Regs.copies (ps.zip ss) (r.set p (r s))).read (p :: ps) = r.read (s :: ss)
      simp only [Regs.read, i1, copies_notIn ps ss _ p h2, read_set_notIn ss r p _ h3]
      simp [Regs.set]

/-- What `compileCode` gives means what the source means. For a body: its operations, run on slots that hold its
variables, give what the body evaluates to (the same value, or both nothing). For the arms of a `cases` on the value
`v` in slot `d`: running the arm of index `t`, or the default, gives what the arms evaluate to for `t` and `v`. -/
def OutOK (ext : Ext) (prim : Prim) (c : Src.Code) (scrut : Option Nat) (next : Nat) (e : Src.Env) (r : Regs)
    (J : Src.Jps) (L : IR.Labels) (out : Out) : Prop :=
  match scrut, out with
  | none, .code ops => ops.exec ext prim L r = c.eval ext prim none J e
  | some d, .alts arms dflt => d < next → ∀ (t : Nat) (v : Val), r d = some v →
      arms.exec ext prim L t (match dflt with | none => none | some dops => dops.exec ext prim L r) r = c.eval ext prim (some (t, v)) J e
  | _, _ => False

theorem compileCode_ok (ext : Ext) (prim : Prim) :
    ∀ (c : Src.Code) (scrut : Option Nat) (jm : JSlots) (m : Slots) (next : Nat) (e : Src.Env) (r : Regs)
      (J : Src.Jps) (L : IR.Labels) (out : Out) (n : Nat),
      compileCode c scrut jm m next = some (out, n) → Inv m next e r → JInv jm next r J L →
      OutOK ext prim c scrut next e r J L out := by
  intro c
  induction c with
  | let_ x v k ih =>
    intro scrut jm m next e r J L out n h inv jinv
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · rename_i vops m1 n1 hv
        split at h
        · rename_i kops n2 hk
          simp only [Option.some.injEq, Prod.mk.injEq] at h
          obtain ⟨rfl, rfl⟩ := h
          have hc := compileVal_correct ext prim hv inv
          simp only [OutOK, Src.Code.eval]
          cases hval : v.eval ext prim e with
          | none => rw [hval] at hc; exact hc kops L
          | some val =>
            rw [hval] at hc
            obtain ⟨r', inv', hfr, hr'⟩ := hc
            rw [hr' kops L]
            have := ih _ _ _ _ _ _ _ _ _ _ hk inv' (jinv.mono (compileVal_next hv) hfr)
            simpa only [OutOK] using this
        · cases h
      · cases h
  | casesBool x f t ihf iht =>
    intro scrut jm m next e r J L out n h inv jinv
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · rename_i d hd
        split at h
        · rename_i fo n1 hf
          split at h
          · rename_i to n2 ht
            simp only [Option.some.injEq, Prod.mk.injEq] at h
            obtain ⟨rfl, rfl⟩ := h
            have rd := (inv x d hd).2
            have h0 := ihf _ _ _ _ _ _ _ _ _ _ hf inv jinv
            have h1 := iht _ _ _ _ _ _ _ _ _ _ ht (inv.mono (compileCode_next _ _ _ _ _ _ _ hf) (fun _ _ => rfl))
              (jinv.mono (compileCode_next _ _ _ _ _ _ _ hf) (fun _ _ => rfl))
            simp only [OutOK] at h0 h1 ⊢
            simp only [Ops.exec, Src.Code.eval, rd]
            cases hx : e x with
            | none => rfl
            | some v =>
              cases v with
              | nat n =>
                match n with
                | 0 => simp only [Arms.exec, ite_true]; exact h0
                | 1 => simp only [Arms.exec, ite_true, Nat.succ_ne_zero, ite_false]; exact h1
                | n + 2 => simp [Arms.exec]
              | ctor t fs => rfl
              | str t => rfl
              | arr t => rfl
              | negSucc t => rfl
              | clo f ar cs => rfl
          · cases h
        · cases h
      · cases h
  | casesNat x z p s ihz ihs =>
    intro scrut jm m next e r J L out n h inv jinv
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · rename_i d hd
        split at h
        · rename_i zo n1 hz
          split at h
          · rename_i so n2 hs
            simp only [Option.some.injEq, Prod.mk.injEq] at h
            obtain ⟨rfl, rfl⟩ := h
            have ⟨ld, rd⟩ := inv x d hd
            have l1 := compileCode_next _ _ _ _ _ _ _ hz
            have l2 := compileCode_next _ _ _ _ _ _ _ hs
            have h0 := ihz _ _ _ _ _ _ _ _ _ _ hz inv jinv
            simp only [OutOK] at h0 ⊢
            simp only [Ops.exec, Src.Code.eval, rd]
            cases hx : e x with
            | none => rfl
            | some v =>
              cases v with
              | nat n =>
                match n with
                | 0 => simp only [Arms.exec, ite_true]; exact h0
                | k + 1 =>
                  have hd2 : d < n2 := by omega
                  simp only [Arms.exec, Nat.succ_ne_zero, ite_false, set_self, set_below hd2, rd, hx, BinOp.eval,
                    BinOp.evalNat, Nat.add_sub_cancel]
                  have h1 := ihs _ _ _ _ (e.set p (some (.nat k)))
                    (((r.set n2 (some (.nat 1))).set n1 (some (.nat k)))) _ _ _ _ hs
                    (inv.bind l1 (Nat.lt_succ_self _) (fun t ht => by
                      have : t < n2 := by omega
                      have htn : t ≠ n1 := by omega
                      simp [Regs.set, htn, Nat.ne_of_lt this]) set_self)
                    (jinv.mono (by omega) (fun t ht => by
                      have : t < n2 := by omega
                      have htn : t ≠ n1 := by omega
                      simp [Regs.set, htn, Nat.ne_of_lt this]))
                  simpa only [OutOK] using h1
              | ctor t fs => rfl
              | str t => rfl
              | arr t => rfl
              | negSucc t => rfl
              | clo f ar cs => rfl
          · cases h
        · cases h
      · cases h
  | cases x tagged alts ih =>
    intro scrut jm m next e r J L out n h inv jinv
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · rename_i d hd
        have ⟨ld, rd⟩ := inv x d hd
        split at h
        · rename_i arms n0 ha
          have ln := compileCode_next _ _ _ _ _ _ _ ha
          cases tagged with
          | false =>
            simp only [Bool.false_eq_true, ite_false, Option.some.injEq, Prod.mk.injEq] at h
            obtain ⟨rfl, rfl⟩ := h
            have hA := ih _ _ _ _ _ _ _ _ _ _ ha inv jinv
            simp only [OutOK] at hA ⊢
            simp only [Ops.exec, Src.Code.eval, rd, Bool.false_eq_true, ite_false]
            cases hx : e x with
            | none => rfl
            | some v =>
              cases v with
              | nat t => simp only [Val.asNat]; exact hA ld t _ (by rw [rd, hx])
              | ctor t fs => rfl
              | str t => rfl
              | arr t => rfl
              | negSucc t => rfl
              | clo f ar cs => rfl
          | true =>
            simp only [ite_true, Option.some.injEq, Prod.mk.injEq] at h
            obtain ⟨rfl, rfl⟩ := h
            simp only [OutOK, Ops.exec, Src.Code.eval, rd, ite_true]
            cases hx : e x with
            | none => rfl
            | some v =>
              dsimp only
              cases ht : v.tag with
              | none => rfl
              | some t =>
                dsimp only
                have hA := ih _ _ _ _ e (r.set n0 (some (.nat t))) _ _ _ _ ha
                  (inv.mono (Nat.le_refl _) (fun s hs => set_below (by omega)))
                  (jinv.mono (Nat.le_refl _) (fun s hs => set_below (by omega)))
                simp only [OutOK] at hA
                simp only [set_self]
                exact hA ld t v (by rw [set_below (by omega), rd, hx])
        · rename_i arms dops n0 ha
          have ln := compileCode_next _ _ _ _ _ _ _ ha
          cases tagged with
          | false =>
            simp only [Bool.false_eq_true, ite_false, Option.some.injEq, Prod.mk.injEq] at h
            obtain ⟨rfl, rfl⟩ := h
            have hA := ih _ _ _ _ _ _ _ _ _ _ ha inv jinv
            simp only [OutOK] at hA ⊢
            simp only [Ops.exec, Src.Code.eval, rd, Bool.false_eq_true, ite_false]
            cases hx : e x with
            | none => rfl
            | some v =>
              cases v with
              | nat t => simp only [Val.asNat]; exact hA ld t _ (by rw [rd, hx])
              | ctor t fs => rfl
              | str t => rfl
              | arr t => rfl
              | negSucc t => rfl
              | clo f ar cs => rfl
          | true =>
            simp only [ite_true, Option.some.injEq, Prod.mk.injEq] at h
            obtain ⟨rfl, rfl⟩ := h
            simp only [OutOK, Ops.exec, Src.Code.eval, rd, ite_true]
            cases hx : e x with
            | none => rfl
            | some v =>
              dsimp only
              cases ht : v.tag with
              | none => rfl
              | some t =>
                dsimp only
                have hA := ih _ _ _ _ e (r.set n0 (some (.nat t))) _ _ _ _ ha
                  (inv.mono (Nat.le_refl _) (fun s hs => set_below (by omega)))
                  (jinv.mono (Nat.le_refl _) (fun s hs => set_below (by omega)))
                simp only [OutOK] at hA
                simp only [set_self]
                exact hA ld t v (by rw [set_below (by omega), rd, hx])
        · cases h
      · cases h
  | alt tag ps body rest ihb ihr =>
    intro scrut jm m next e r J L out n h inv jinv
    cases scrut with
    | none => simp [compileCode] at h
    | some d =>
      simp only [compileCode] at h
      cases hbf : bindFields d ps 0 m next with
      | mk pops rest0 =>
        cases rest0 with
        | mk m1 n1 =>
          rw [hbf] at h
          simp only at h
          split at h
          · rename_i bops n2 hb
            split at h
            · rename_i arms dflt n3 hr
              simp only [Option.some.injEq, Prod.mk.injEq] at h
              obtain ⟨rfl, rfl⟩ := h
              have l1 := bindFields_next _ _ _ _ _ _ _ _ hbf
              have l2 := compileCode_next _ _ _ _ _ _ _ hb
              simp only [OutOK]
              intro hd t v hv
              simp only [Arms.exec, Src.Code.eval]
              by_cases htt : t = tag
              · simp only [htt, ite_true]
                have hf := bindFields_correct ext prim d v ps 0 m next e r pops m1 n1 hbf inv hd hv
                cases hbe : Src.Env.bindFields e v ps 0 with
                | none => rw [hbe] at hf; exact hf bops L
                | some e' =>
                  rw [hbe] at hf
                  obtain ⟨r', inv', hfr, hk⟩ := hf
                  rw [hk bops L]
                  have := ihb _ _ _ _ _ _ _ _ _ _ hb inv' (jinv.mono l1 hfr)
                  simpa only [OutOK] using this
              · simp only [htt, ite_false]
                have := ihr _ _ _ _ _ _ _ _ _ _ hr (inv.mono (by omega : next ≤ n2) (fun _ _ => rfl))
                  (jinv.mono (by omega : next ≤ n2) (fun _ _ => rfl))
                simp only [OutOK] at this
                exact this (by omega) t v hv
            · cases h
          · cases h
  | altEnd =>
    intro scrut jm m next e r J L out n h inv jinv
    cases scrut with
    | none => simp [compileCode] at h
    | some d =>
      simp only [compileCode, Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl⟩ := h
      simp only [OutOK]
      intro _ t v _
      rfl
  | altDefault k ih =>
    intro scrut jm m next e r J L out n h inv jinv
    cases scrut with
    | none => simp [compileCode] at h
    | some d =>
      simp only [compileCode] at h
      split at h
      · rename_i ops n0 hk
        simp only [Option.some.injEq, Prod.mk.injEq] at h
        obtain ⟨rfl, rfl⟩ := h
        have := ih _ _ _ _ _ _ _ _ _ _ hk inv jinv
        simp only [OutOK] at this ⊢
        intro _ t v _
        simp only [Arms.exec, Src.Code.eval]
        exact this
      · cases h
  | ret x =>
    intro scrut jm m next e r J L out n h inv jinv
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · rename_i s hs
        simp only [Option.some.injEq, Prod.mk.injEq] at h
        obtain ⟨rfl, rfl⟩ := h
        simp only [OutOK, Ops.exec, Src.Code.eval, (inv x s hs).2]
      · cases h

  | jp j ps body k ihb ihk =>
    intro scrut jm m next e r J L out n h inv jinv
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      cases hbp : bindParams ps m next with
      | mk m1 sl =>
        rw [hbp] at h
        simp only at h
        split at h
        · rename_i kops n1 hk
          split at h
          · rename_i bops n2 hb
            simp only [Option.some.injEq, Prod.mk.injEq] at h
            obtain ⟨rfl, rfl⟩ := h
            have l1 := compileCode_next _ _ _ _ _ _ _ hk
            simp only [OutOK, Ops.exec, Src.Code.eval]
            have hk' := ihk _ _ _ _ e r (J.set j (fun vs => body.eval ext prim none J (e.bindAll ps vs)))
              (L.set j (fun r' => bops.exec ext prim L r')) _ _ hk
              (inv.mono (Nat.le_add_right _ _) (fun _ _ => rfl)) ?_
            · simpa only [OutOK] using hk'
            · intro j' ps' hj'
              simp only [JSlots.find] at hj'
              by_cases hjj : j' = j
              · simp only [hjj, ite_true, Option.some.injEq] at hj'
                subst hj'
                refine ⟨fun vs => body.eval ext prim none J (e.bindAll ps vs), fun r' => bops.exec ext prim L r', next,
                  by simp [Src.Jps.set, hjj], by simp [IR.Labels.set, hjj], Nat.le_add_right _ _,
                  bindParams_ge _ _ _ _ _ hbp, ?_⟩
                intro r' vs hfr hread
                have inv1 := bindParams_inv _ _ _ _ _ _ _ _ hbp (inv.mono (Nat.le_refl _) hfr) hread
                have hb' := ihb _ _ _ _ _ r' J L _ _ hb (inv1.mono l1 (fun _ _ => rfl))
                  (jinv.mono (by omega) hfr)
                simpa only [OutOK] using hb'
              · simp only [hjj, ite_false] at hj'
                obtain ⟨f, g, nJ, hf, hg, hle, hps, hrel⟩ := jinv j' ps' hj'
                exact ⟨f, g, nJ, by simp [Src.Jps.set, hjj, hf], by simp [IR.Labels.set, hjj, hg], by omega, hps,
                  hrel⟩
          · cases h
        · cases h
  | jmp j args =>
    intro scrut jm m next e r J L out n h inv jinv
    cases scrut with
    | some d => simp [compileCode] at h
    | none =>
      simp only [compileCode] at h
      split at h
      · rename_i ps ss hj hss
        split at h
        · rename_i hok
          simp only [Option.some.injEq, Prod.mk.injEq] at h
          obtain ⟨rfl, rfl⟩ := h
          obtain ⟨f, g, nJ, hf, hg, hle, hps, hrel⟩ := jinv j ps hj
          have rd := inv.read args ss hss
          have ⟨c1, c2⟩ := copies_read ps ss r hok
          simp only [OutOK, Ops.exec, Src.Code.eval, c2, rd, hf, hg]
          cases hvs : e.read args with
          | none => rfl
          | some vs =>
            exact hrel _ vs (fun s hs => copies_notIn ps ss r s (hps s hs)) (by rw [c1, rd, hvs])
        · cases h
      · cases h

/-- The operations of a body, run on slots that hold its variables, give what the body evaluates to: the same
value, or both nothing. -/
theorem compileCode_correct (ext : Ext) (prim : Prim) (c : Src.Code) (jm : JSlots) (m : Slots) (next : Nat)
    (e : Src.Env) (r : Regs) (J : Src.Jps) (L : IR.Labels) (ops : Ops) (n : Nat)
    (h : compileCode c none jm m next = some (.code ops, n)) (inv : Inv m next e r) (jinv : JInv jm next r J L) :
    ops.exec ext prim L r = c.eval ext prim none J e := by
  have := compileCode_ok ext prim c none jm m next e r J L _ n h inv jinv
  simpa only [OutOK] using this

theorem paramSlots_find : ∀ (p x s : Nat), (paramSlots p).find x = some s → s = x ∧ x < p := by
  intro p
  induction p with
  | zero => intro x s h; simp [paramSlots, Slots.find] at h
  | succ n ih =>
    intro x s h
    simp only [paramSlots, Slots.find] at h
    by_cases hx : x = n
    · simp only [hx, ite_true, Option.some.injEq] at h
      omega
    · simp only [hx, ite_false] at h
      have := ih x s h
      omega

/-- A function: the lowered one returns what the source one does on every argument list. -/
theorem compileFun_correct (ext : Ext) (prim : Prim) {f : Src.Fun} {g : IR.Fun}
    (h : compileFun f = some g) (args : List (Option Val)) : g.run ext prim args = f.run ext prim args := by
  simp only [compileFun] at h
  split at h
  · rename_i ops n hc
    simp only [Option.some.injEq] at h
    subst h
    simp only [IR.Fun.run, Src.Fun.run]
    split
    · refine compileCode_correct ext prim _ _ _ _ _ _ _ _ _ _ hc ?_ ?_
      · intro x s hs
        have ⟨h1, h2⟩ := paramSlots_find _ _ _ hs
        subst h1
        exact ⟨h2, rfl⟩
      · intro j ps hj
        simp [JSlots.find] at hj
    · rfl
  · cases h

/-- `ip` holds the lowering of every function of `sp`, at the same index, and nothing else. -/
def Compiled (sp : Src.Prog) (ip : IR.Prog) : Prop :=
  ∀ i, match sp i with
    | some f => ∃ g, compileFun f = some g ∧ ip i = some g
    | none => ip i = none

/-- A module: with calls nested at most `fuel` deep, every function of the lowered module returns what the source
function returns, on every argument list, whatever the functions outside the fragment (`ext`) do. -/
theorem compileProg_correct (ext : Ext) (prim : Prim) {sp : Src.Prog} {ip : IR.Prog}
    (h : Compiled sp ip) : ∀ (fuel i : Nat) (args : List (Option Val)),
      IR.Prog.run ext prim ip fuel i args = Src.Prog.run ext prim sp fuel i args := by
  intro fuel
  induction fuel with
  | zero => intro i args; rfl
  | succ n ih =>
    intro i args
    have hi := h i
    simp only [IR.Prog.run, Src.Prog.run]
    cases hs : sp i with
    | none => rw [hs] at hi; simp only [hi]
    | some f =>
      rw [hs] at hi
      obtain ⟨g, hg, hip⟩ := hi
      simp only [hip]
      have : IR.Prog.run ext prim ip n = Src.Prog.run ext prim sp n := funext fun j => funext fun a => ih j a
      rw [this]
      exact compileFun_correct _ prim hg args

theorem compiled_ofList (l : List (Nat × Src.Fun)) (h : l.all (fun p => (compileFun p.2).isSome) = true) :
    Compiled (Src.Prog.ofList l) (compileProg l) := by
  intro i
  cases hs : Src.Prog.ofList l i with
  | none => simp only [compileProg, hs]
  | some f =>
    have hf : (compileFun f).isSome = true := by
      induction l with
      | nil => cases hs
      | cons p l ih =>
        obtain ⟨j, g⟩ := p
        simp only [List.all_cons, Bool.and_eq_true] at h
        simp only [Src.Prog.ofList] at hs
        by_cases hi : i = j
        · simp only [hi, ite_true, Option.some.injEq] at hs
          subst hs
          exact h.1
        · simp only [hi, ite_false] at hs
          exact ih h.2 hs
    cases hg : compileFun f with
    | none => rw [hg] at hf; cases hf
    | some g => exact ⟨g, hg, by simp only [compileProg, hs, hg]⟩

/-- The module `compileProg l`, when every function of `l` is lowered: it runs as `l` does. -/
theorem compileProg_ofList_correct (ext : Ext) (prim : Prim) (l : List (Nat × Src.Fun))
    (h : l.all (fun p => (compileFun p.2).isSome) = true) (fuel i : Nat) (args : List (Option Val)) :
    IR.Prog.run ext prim (compileProg l) fuel i args = Src.Prog.run ext prim (Src.Prog.ofList l) fuel i args :=
  compileProg_correct ext prim (compiled_ofList l h) fuel i args

end PathBProved
