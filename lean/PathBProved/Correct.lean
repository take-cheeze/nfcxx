import PathBProved.Compile

/-!
The lowering keeps the meaning: the operations `compileCode` gives for a body run to what the body evaluates to,
whatever the functions outside the fragment do (`compileCode_correct`); so does a whole function (`compileFun_correct`),
and so does a module whose functions call each other (`compileProg_correct`).
-/

namespace PathBProved

open IR (Op Ops Arms Regs)

/-- The slots hold the variables: each variable in scope has a slot below `next` that holds its value. -/
def Inv (m : Slots) (next : Nat) (e : Src.Env) (r : Regs) : Prop :=
  ∀ x s, m.find x = some s → s < next ∧ r s = e x

theorem Inv.bind {m : Slots} {next : Nat} {e : Src.Env} {r r' : Regs} {x d n' : Nat} {v : Option Nat}
    (inv : Inv m next e r) (hd : next ≤ d) (hn : d < n') (hr : ∀ s, s < next → r' s = r s) (hv : r' d = v) :
    Inv ((x, d) :: m) n' (e.set x v) r' := by
  intro y s h
  simp only [Slots.find] at h
  by_cases hy : y = x
  · simp only [hy, if_true, Option.some.injEq] at h
    subst h
    exact ⟨hn, by simp [Src.Env.set, hy, hv]⟩
  · simp only [hy, if_false] at h
    have ⟨h1, h2⟩ := inv y s h
    exact ⟨by omega, by simp [Src.Env.set, hy, hr s h1, h2]⟩

theorem Inv.alias {m : Slots} {next : Nat} {e : Src.Env} {r : Regs} {x y s : Nat}
    (inv : Inv m next e r) (hs : m.find y = some s) : Inv ((x, s) :: m) next (e.set x (e y)) r := by
  intro z t h
  simp only [Slots.find] at h
  by_cases hz : z = x
  · simp only [hz, if_true, Option.some.injEq] at h
    subst h
    have ⟨h1, h2⟩ := inv y s hs
    exact ⟨h1, by simp [Src.Env.set, hz, h2]⟩
  · simp only [hz, if_false] at h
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

theorem set_below {r : Regs} {d s : Nat} {v : Option Nat} (h : s < d) : r.set d v s = r s := by
  simp [Regs.set, Nat.ne_of_lt h]

theorem set_self {r : Regs} {d : Nat} {v : Option Nat} : r.set d v d = v := by
  simp [Regs.set]

theorem compileVal_next {m m1 : Slots} {next x n1 : Nat} {v : Src.Val} {ops : List Op}
    (h : compileVal m next x v = some (ops, m1, n1)) : next ≤ n1 := by
  cases v <;> simp only [compileVal] at h <;> (try split at h) <;>
    first
    | (simp only [Option.some.injEq, Prod.mk.injEq] at h; omega)
    | cases h

/-- A `let`: when its value can be computed, its operations leave the slots holding the variables with the new one
bound; when it cannot, they are stuck. -/
theorem compileVal_correct (ext : Nat → List Nat → Option Nat) {m m1 : Slots} {next x n1 : Nat} {v : Src.Val}
    {ops : List Op} {e : Src.Env} {r : Regs}
    (h : compileVal m next x v = some (ops, m1, n1)) (inv : Inv m next e r) :
    match v.eval ext e with
    | some val => ∃ r', Inv m1 n1 (e.set x val) r' ∧ ∀ k, (Ops.prepend ops k).exec ext r = k.exec ext r'
    | none => ∀ k, (Ops.prepend ops k).exec ext r = none := by
  cases v with
  | lit n =>
    simp only [compileVal, Option.some.injEq, Prod.mk.injEq] at h
    obtain ⟨rfl, rfl, rfl⟩ := h
    exact ⟨r.set next (some n), inv.bind (Nat.le_refl _) (Nat.lt_succ_self _) (fun s hs => set_below hs) set_self,
      fun k => by simp [Ops.prepend, Ops.exec]⟩
  | boolLit b =>
    simp only [compileVal, Option.some.injEq, Prod.mk.injEq] at h
    obtain ⟨rfl, rfl, rfl⟩ := h
    exact ⟨r.set next (some b.toNat),
      inv.bind (Nat.le_refl _) (Nat.lt_succ_self _) (fun s hs => set_below hs) set_self,
      fun k => by simp [Ops.prepend, Ops.exec]⟩
  | alias y =>
    simp only [compileVal] at h
    split at h
    · rename_i s hs
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      exact ⟨r, inv.alias hs, fun k => rfl⟩
    · cases h
  | bin op a b =>
    simp only [compileVal] at h
    split at h
    · rename_i sa sb ha hb
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have ra := (inv a sa ha).2
      have rb := (inv b sb hb).2
      simp only [Src.Val.eval]
      cases hx : e a with
      | none => intro k; simp [Ops.prepend, Ops.exec, ra, hx]
      | some vx =>
        cases hy : e b with
        | none => intro k; simp [Ops.prepend, Ops.exec, ra, rb, hx, hy]
        | some vy =>
          exact ⟨r.set next (some (op.eval vx vy)),
            inv.bind (Nat.le_refl _) (Nat.lt_succ_self _) (fun s hs => set_below hs) set_self,
            fun k => by simp [Ops.prepend, Ops.exec, ra, rb, hx, hy]⟩
    · cases h
  | succ a =>
    simp only [compileVal] at h
    split at h
    · rename_i sa ha
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have ⟨la, ra⟩ := inv a sa ha
      simp only [Src.Val.eval]
      cases hx : e a with
      | none => intro k; simp [Ops.prepend, Ops.exec, set_below la, ra, hx]
      | some vx =>
        refine ⟨(r.set next (some 1)).set (next + 1) (some (vx + 1)),
          inv.bind (Nat.le_succ _) (Nat.lt_succ_self _)
            (fun s hs => by rw [set_below (Nat.lt_succ_of_lt hs), set_below hs]) set_self, fun k => ?_⟩
        simp [Ops.prepend, Ops.exec, set_below la, set_self, ra, hx, BinOp.eval]
    · cases h
  | call f args =>
    simp only [compileVal] at h
    split at h
    · rename_i ss hss
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl, rfl⟩ := h
      have rd := inv.read args ss hss
      simp only [Src.Val.eval]
      cases hvs : e.read args with
      | none => intro k; simp [Ops.prepend, Ops.exec, rd, hvs]
      | some vs =>
        cases hv : ext f vs with
        | none => simp only [hv]; intro k; simp [Ops.prepend, Ops.exec, rd, hvs, hv]
        | some v =>
          simp only [hv]
          exact ⟨r.set next (some v),
            inv.bind (Nat.le_refl _) (Nat.lt_succ_self _) (fun s hs => set_below hs) set_self,
            fun k => by simp [Ops.prepend, Ops.exec, rd, hvs, hv]⟩
    · cases h
  | closure f arity =>
    simp only [compileVal, Option.some.injEq, Prod.mk.injEq] at h
    obtain ⟨rfl, rfl, rfl⟩ := h
    exact ⟨r.set next none, inv.bind (Nat.le_refl _) (Nat.lt_succ_self _) (fun s hs => set_below hs) set_self,
      fun k => by simp [Ops.prepend, Ops.exec]⟩

theorem compileCode_next : ∀ (c : Src.Code) (m : Slots) (next : Nat) (ops : Ops) (n : Nat),
    compileCode c m next = some (ops, n) → next ≤ n := by
  intro c
  induction c with
  | let_ x v k ih =>
    intro m next ops n h
    simp only [compileCode] at h
    split at h
    · rename_i vops m1 n1 hv
      split at h
      · rename_i kops n2 hk
        simp only [Option.some.injEq, Prod.mk.injEq] at h
        have := compileVal_next hv
        have := ih _ _ _ _ hk
        omega
      · cases h
    · cases h
  | casesBool x f t ihf iht =>
    intro m next ops n h
    simp only [compileCode] at h
    split at h
    · split at h
      · rename_i fo n1 hf
        split at h
        · rename_i to n2 ht
          simp only [Option.some.injEq, Prod.mk.injEq] at h
          have := ihf _ _ _ _ hf
          have := iht _ _ _ _ ht
          omega
        · cases h
      · cases h
    · cases h
  | casesNat x z p s ihz ihs =>
    intro m next ops n h
    simp only [compileCode] at h
    split at h
    · split at h
      · rename_i zo n1 hz
        split at h
        · rename_i so n2 hs
          simp only [Option.some.injEq, Prod.mk.injEq] at h
          have := ihz _ _ _ _ hz
          have := ihs _ _ _ _ hs
          omega
        · cases h
      · cases h
    · cases h
  | ret x =>
    intro m next ops n h
    simp only [compileCode] at h
    split at h
    · simp only [Option.some.injEq, Prod.mk.injEq] at h
      omega
    · cases h

/-- The operations of a body, run on slots that hold its variables, give what the body evaluates to: the same
number, or both nothing. -/
theorem compileCode_correct (ext : Nat → List Nat → Option Nat) :
    ∀ (c : Src.Code) (m : Slots) (next : Nat) (e : Src.Env) (r : Regs) (ops : Ops) (n : Nat),
      compileCode c m next = some (ops, n) → Inv m next e r → ops.exec ext r = c.eval ext e := by
  intro c
  induction c with
  | let_ x v k ih =>
    intro m next e r ops n h inv
    simp only [compileCode] at h
    split at h
    · rename_i vops m1 n1 hv
      split at h
      · rename_i kops n2 hk
        simp only [Option.some.injEq, Prod.mk.injEq] at h
        obtain ⟨rfl, rfl⟩ := h
        have hc := compileVal_correct ext hv inv
        simp only [Src.Code.eval]
        cases hval : v.eval ext e with
        | none => rw [hval] at hc; exact hc kops
        | some val =>
          rw [hval] at hc
          obtain ⟨r', inv', hr'⟩ := hc
          rw [hr' kops]
          exact ih _ _ _ _ _ _ hk inv'
      · cases h
    · cases h
  | casesBool x f t ihf iht =>
    intro m next e r ops n h inv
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
          simp only [Ops.exec, Src.Code.eval, rd]
          cases hx : e x with
          | none => rfl
          | some v =>
            match v with
            | 0 => simp only [Arms.exec, if_true]; exact ihf _ _ _ _ _ _ hf inv
            | 1 =>
              simp only [Arms.exec, if_true, Nat.succ_ne_zero, if_false]
              exact iht _ _ _ _ _ _ ht (inv.mono (compileCode_next _ _ _ _ _ hf) (fun _ _ => rfl))
            | n + 2 => simp [Arms.exec]
        · cases h
      · cases h
    · cases h
  | casesNat x z p s ihz ihs =>
    intro m next e r ops n h inv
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
          have l1 := compileCode_next _ _ _ _ _ hz
          have l2 := compileCode_next _ _ _ _ _ hs
          simp only [Ops.exec, Src.Code.eval, rd]
          cases hx : e x with
          | none => rfl
          | some v =>
            match v with
            | 0 => simp only [Arms.exec, if_true]; exact ihz _ _ _ _ _ _ hz inv
            | k + 1 =>
              have hd2 : d < n2 := by omega
              simp only [Arms.exec, Nat.succ_ne_zero, if_false, set_self, set_below hd2, rd, hx, BinOp.eval,
                Nat.add_sub_cancel]
              refine ihs _ _ _ _ _ _ hs (inv.bind l1 (Nat.lt_succ_self _) (fun t ht => ?_) set_self)
              have : t < n2 := by omega
              by_cases htn : t = n1
              · omega
              · simp [Regs.set, htn, Nat.ne_of_lt this]
        · cases h
      · cases h
    · cases h
  | ret x =>
    intro m next e r ops n h inv
    simp only [compileCode] at h
    split at h
    · rename_i s hs
      simp only [Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨rfl, rfl⟩ := h
      simp only [Ops.exec, Src.Code.eval, (inv x s hs).2]
    · cases h

theorem paramSlots_find : ∀ (p x s : Nat), (paramSlots p).find x = some s → s = x ∧ x < p := by
  intro p
  induction p with
  | zero => intro x s h; simp [paramSlots, Slots.find] at h
  | succ n ih =>
    intro x s h
    simp only [paramSlots, Slots.find] at h
    by_cases hx : x = n
    · simp only [hx, if_true, Option.some.injEq] at h
      omega
    · simp only [hx, if_false] at h
      have := ih x s h
      omega

/-- A function: the lowered one returns what the source one does on every argument list. -/
theorem compileFun_correct (ext : Nat → List Nat → Option Nat) {f : Src.Fun} {g : IR.Fun}
    (h : compileFun f = some g) (args : List Nat) : g.run ext args = f.run ext args := by
  simp only [compileFun] at h
  split at h
  · rename_i ops n hc
    simp only [Option.some.injEq] at h
    subst h
    simp only [IR.Fun.run, Src.Fun.run]
    split
    · refine compileCode_correct ext _ _ _ _ _ _ _ hc ?_
      intro x s hs
      have ⟨h1, h2⟩ := paramSlots_find _ _ _ hs
      subst h1
      exact ⟨h2, rfl⟩
    · rfl
  · cases h

/-- `ip` holds the lowering of every function of `sp`, at the same index, and nothing else. -/
def Compiled (sp : Src.Prog) (ip : IR.Prog) : Prop :=
  ∀ i, match sp i with
    | some f => ∃ g, compileFun f = some g ∧ ip i = some g
    | none => ip i = none

/-- A module: with calls nested at most `fuel` deep, every function of the lowered module returns what the source
function returns, on every argument list, whatever the functions outside the fragment (`ext`) do. -/
theorem compileProg_correct (ext : Nat → List Nat → Option Nat) {sp : Src.Prog} {ip : IR.Prog}
    (h : Compiled sp ip) : ∀ (fuel i : Nat) (args : List Nat),
      IR.Prog.run ext ip fuel i args = Src.Prog.run ext sp fuel i args := by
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
      have : IR.Prog.run ext ip n = Src.Prog.run ext sp n := funext fun j => funext fun a => ih j a
      rw [this]
      exact compileFun_correct _ hg args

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
        · simp only [hi, if_true, Option.some.injEq] at hs
          subst hs
          exact h.1
        · simp only [hi, if_false] at hs
          exact ih h.2 hs
    cases hg : compileFun f with
    | none => rw [hg] at hf; cases hf
    | some g => exact ⟨g, hg, by simp only [compileProg, hs, hg]⟩

/-- The module `compileProg l`, when every function of `l` is lowered: it runs as `l` does. -/
theorem compileProg_ofList_correct (ext : Nat → List Nat → Option Nat) (l : List (Nat × Src.Fun))
    (h : l.all (fun p => (compileFun p.2).isSome) = true) (fuel i : Nat) (args : List Nat) :
    IR.Prog.run ext (compileProg l) fuel i args = Src.Prog.run ext (Src.Prog.ofList l) fuel i args :=
  compileProg_correct ext (compiled_ofList l h) fuel i args

end PathBProved
