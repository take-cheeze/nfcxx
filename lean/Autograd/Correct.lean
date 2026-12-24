import Autograd.Graph

/-!
`backward` is correct: the gradients it emits are the transpose of the program's derivative.

For a shape-checked program, any input values, any seed `g` (the adjoint of the output) and any input tangents `d`:

    sum over the inputs j of ⟨grad j, d j⟩  =  ⟨g, tangent of the output along d⟩

(`backward_correct`). The tangent is `runT`, the table of derivatives in `Autograd/Graph.lean`; `⟨·,·⟩` is the inner
product over the value's shape. The identity holds in every commutative ring and for every choice of the transcendental
functions, for programs of any length and tensors of any size.
-/

set_option linter.unusedSectionVars false

namespace Nfcxx.Autograd

variable {R : Type} [CRing R]

theorem upd_same {α : Type} (env : Nat → α) (n : Nat) (v : α) : upd env n v n = v := by
  simp [upd]

theorem upd_ne {α : Type} (env : Nat → α) {n j : Nat} (v : α) (h : j ≠ n) : upd env n v j = env j := by
  simp [upd, h]

theorem run_lt (F : Fns R) (ops : List Op) (n : Nat) (env : Nat → T R) {j : Nat} (h : j < n) :
    run F ops n env j = env j := by
  induction ops generalizing n env with
  | nil => rfl
  | cons op ops ih =>
    simp only [run]
    rw [ih (n + 1) _ (Nat.lt_succ_of_lt h), upd_ne _ _ (Nat.ne_of_lt h)]

theorem runT_lt (F : Fns R) (ops : List Op) (n : Nat) (env denv : Nat → T R) {j : Nat} (h : j < n) :
    runT F ops n env denv j = denv j := by
  induction ops generalizing n env denv with
  | nil => rfl
  | cons op ops ih =>
    simp only [runT]
    rw [ih (n + 1) _ _ (Nat.lt_succ_of_lt h), upd_ne _ _ (Nat.ne_of_lt h)]

theorem run_append (F : Fns R) (ops : List Op) (op : Op) (n : Nat) (env : Nat → T R) :
    run F (ops ++ [op]) n env
      = upd (run F ops n env) (n + ops.length) (evalOp F (run F ops n env) op) := by
  induction ops generalizing n env with
  | nil => rfl
  | cons o ops ih =>
    have e : n + 1 + ops.length = n + (o :: ops).length := by simp only [List.length_cons]; omega
    show run F (ops ++ [op]) (n + 1) (upd env n (evalOp F env o)) = _
    rw [ih, e]
    rfl

/-! ## An instruction reads its operands only -/

theorem args_lt {shp : Nat → Shape} {n : Nat} {op : Op} (h : opOk shp n op = true) :
    ∀ a, a ∈ op.args → a < n := by
  intro x hx
  cases op with
  | bmatmul bs m k c a b =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false] at hx
    cases hx with
    | inl e => rw [e]; exact h.1.1.1.1
    | inr e => rw [e]; exact h.1.1.1.2
  | add a b | sub a b | mul a b | div a b =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false] at hx
    cases hx with
    | inl e => rw [e]; exact h.1.1.1
    | inr e => rw [e]; exact h.1.1.2
  | matmul k a b =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false] at hx
    cases hx with
    | inl e => rw [e]; exact h.1.1
    | inr e => rw [e]; exact h.1.2
  | neg a | ident a | exp a | tanh a | sigmoid a | relu a | sign a | transpose a | recip a | sqrt a | log a
  | abs a | erf _ a | softplus a | scale _ a | shift _ a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false] at hx
    rw [hx]; exact h.1
  | expand pre sa t a | sumTo pre sa t a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false] at hx
    rw [hx]; exact h.1.1.1
  | ones s => simp [Op.args] at hx
  | konst id s => simp [Op.args] at hx
  | rmax sa t a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false] at hx
    rw [hx]; exact h.1.1.1
  | rmaxsel sa t a y =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false] at hx
    cases hx with
    | inl e => rw [e]; exact h.1.1.1.1.1
    | inr e => rw [e]; exact h.1.1.1.1.2
  | squeeze m a | unsqueeze m a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false] at hx
    rw [hx]; exact h.1
  | softmax sa t a | logsoftmax sa t a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false] at hx
    rw [hx]; exact h.1.1.1
  | btranspose bs m c a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false] at hx
    rw [hx]; exact h.1.1
  | reshape s s' a | take bs k tb a | put bs k tb a | drop bs m k b e post a | pad bs m k b e post a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false] at hx
    rw [hx]; exact h.1.1.1

theorem evalOp_congr (F : Fns R) {env env' : Nat → T R} {op : Op}
    (h : ∀ a, a ∈ op.args → env a = env' a) : evalOp F env op = evalOp F env' op := by
  cases op <;> simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false,
    forall_eq_or_imp, forall_eq] at h <;> simp only [evalOp] <;> first | rfl | rw [h.1, h.2] | rw [h.1] | rw [h]

theorem tanOp_congr (F : Fns R) {env env' denv denv' : Nat → T R} {op : Op}
    (h : ∀ a, a ∈ op.args → env a = env' a) (hd : ∀ a, a ∈ op.args → denv a = denv' a) :
    tanOp F env denv op = tanOp F env' denv' op := by
  cases op <;> simp only [Op.args, List.mem_cons, List.mem_singleton, List.not_mem_nil, or_false,
    forall_eq_or_imp, forall_eq] at h hd <;> simp only [tanOp] <;>
    first | rfl | rw [h.1, h.2, hd.1, hd.2] | rw [hd.1, hd.2] | rw [h, hd] | rw [hd]

/-! ## The forward program, seen from its final environment -/

/--
Every instruction of `ops` (the first one defining value `n`) is shape-checked, and the environments `E` (values) and
`D` (tangents) hold what it computes from them.
-/
def Good (F : Fns R) (shp : Nat → Shape) (E D : Nat → T R) : List Op → Nat → Prop
  | [], _ => True
  | op :: ops, n =>
    opOk shp n op = true ∧ E n = evalOp F E op ∧ D n = tanOp F E D op ∧ Good F shp E D ops (n + 1)

theorem good_congr (F : Fns R) (shp : Nat → Shape) {E D E' D' : Nat → T R} (ops : List Op) (n : Nat)
    (hE : ∀ x, x < n + ops.length → E x = E' x) (hD : ∀ x, x < n + ops.length → D x = D' x)
    (h : Good F shp E D ops n) : Good F shp E' D' ops n := by
  induction ops generalizing n with
  | nil => trivial
  | cons op ops ih =>
    obtain ⟨hok, he, hd, hrest⟩ := h
    simp only [List.length_cons] at hE hD
    have hlt : ∀ a, a ∈ op.args → a < n + (ops.length + 1) :=
      fun a ha => Nat.lt_of_lt_of_le (args_lt hok a ha) (Nat.le_add_right _ _)
    refine ⟨hok, ?_, ?_, ih (n + 1) (fun x hx => hE x (by omega)) (fun x hx => hD x (by omega)) hrest⟩
    · rw [← hE n (by omega), he]
      exact evalOp_congr F (fun a ha => hE a (hlt a ha))
    · rw [← hD n (by omega), hd]
      exact tanOp_congr F (fun a ha => hE a (hlt a ha)) (fun a ha => hD a (hlt a ha))

theorem good_run (F : Fns R) (shp : Nat → Shape) (ops : List Op) (n : Nat) (env denv : Nat → T R)
    (h : wfProg shp ops n = true) : Good F shp (run F ops n env) (runT F ops n env denv) ops n := by
  induction ops generalizing n env denv with
  | nil => trivial
  | cons op ops ih =>
    simp only [wfProg, Bool.and_eq_true] at h
    obtain ⟨hok, hrest⟩ := h
    have hargs := args_lt hok
    simp only [run, runT]
    refine ⟨hok, ?_, ?_, ih (n + 1) _ _ hrest⟩
    · rw [run_lt F ops (n + 1) _ (Nat.lt_succ_self n), upd_same]
      apply evalOp_congr
      intro a ha
      rw [run_lt F ops (n + 1) _ (Nat.lt_succ_of_lt (hargs a ha)), upd_ne _ _ (Nat.ne_of_lt (hargs a ha))]
    · rw [runT_lt F ops (n + 1) _ _ (Nat.lt_succ_self n), upd_same]
      apply tanOp_congr
      · intro a ha
        rw [run_lt F ops (n + 1) _ (Nat.lt_succ_of_lt (hargs a ha)), upd_ne _ _ (Nat.ne_of_lt (hargs a ha))]
      · intro a ha
        rw [runT_lt F ops (n + 1) _ _ (Nat.lt_succ_of_lt (hargs a ha)),
          upd_ne _ _ (Nat.ne_of_lt (hargs a ha))]

/-! ## The backward sweep -/

/-- What the sweep is run against: the forward program's final values `E` and tangents `D`, and the seed. -/
structure Ctx (R : Type) where
  F : Fns R
  shp : Nat → Shape
  /-- The number of forward values; the seed is value `N`. -/
  N : Nat
  E : Nat → T R
  D : Nat → T R
  seed : T R

variable (c : Ctx R)

/-- The values after running the emitted code: forward values below `N`, the seed at `N`, emitted values above. -/
def B (st : St) : Nat → T R := run c.F st.code (c.N + 1) (upd c.E c.N c.seed)

/-- The adjoint of each value accumulated so far. -/
def A (st : St) : Nat → T R := fun j =>
  match st.adj j with
  | some a => B c st a
  | none => tzero

/-- The sum over the values below `k` of `⟨adjoint, tangent⟩`. -/
def S (k : Nat) (Aj : Nat → T R) : R := sum k (fun j => dot (c.shp j) (Aj j) (c.D j))

structure WfSt (st : St) : Prop where
  next_eq : st.next = c.N + 1 + st.code.length
  adj_lt : ∀ j a, st.adj j = some a → a < st.next

theorem B_fwd (st : St) {x : Nat} (h : x < c.N) : B c st x = c.E x := by
  unfold B
  rw [run_lt c.F st.code (c.N + 1) _ (Nat.lt_succ_of_lt h), upd_ne _ _ (Nat.ne_of_lt h)]

theorem B_seed (st : St) : B c st c.N = c.seed := by
  unfold B
  rw [run_lt c.F st.code (c.N + 1) _ (Nat.lt_succ_self _), upd_same]

theorem push_B {st : St} (h : WfSt c st) (op : Op) :
    B c (push st op) = upd (B c st) st.next (evalOp c.F (B c st) op) := by
  unfold B
  rw [push_code, run_append, h.next_eq]

theorem push_wf {st : St} (h : WfSt c st) (op : Op) : WfSt c (push st op) where
  next_eq := by
    rw [push_code, List.length_append, List.length_singleton]
    show st.next + 1 = c.N + 1 + (st.code.length + 1)
    rw [h.next_eq]; omega
  adj_lt := fun j a hj => Nat.lt_succ_of_lt (h.adj_lt j a hj)

theorem push_keep {st : St} (h : WfSt c st) (op : Op) {x : Nat} (hx : x < st.next) :
    B c (push st op) x = B c st x := by
  rw [push_B c h, upd_ne _ _ (Nat.ne_of_lt hx)]

theorem push_val {st : St} (h : WfSt c st) (op : Op) :
    B c (push st op) st.next = evalOp c.F (B c st) op := by
  rw [push_B c h, upd_same]

theorem push_A {st : St} (h : WfSt c st) (op : Op) : A c (push st op) = A c st := by
  funext j
  show (match st.adj j with | some a => B c (push st op) a | none => tzero)
     = (match st.adj j with | some a => B c st a | none => tzero)
  cases hj : st.adj j with
  | none => rfl
  | some a => exact push_keep c h op (h.adj_lt j a hj)

theorem S_upd {k a : Nat} (ha : a < k) (Aj : Nat → T R) (x : T R) :
    S c k (upd Aj a (tadd (Aj a) x)) = S c k Aj + dot (c.shp a) x (c.D a) := by
  unfold S
  apply sum_update ha
  · intro j hj
    rw [upd_ne _ _ hj]
  · rw [upd_same, dot_add_left]

theorem tadd_tzero_left (x : T R) : tadd tzero x = x := by
  funext ix
  exact rzero_add _

theorem setAdj_wf {st : St} (h : WfSt c st) {a v : Nat} (hv : v < st.next) : WfSt c (setAdj st a v) where
  next_eq := h.next_eq
  adj_lt := by
    intro j x hj
    rw [setAdj_adj] at hj
    show x < st.next
    by_cases hja : j = a
    · rw [hja, upd_same] at hj
      cases hj
      exact hv
    · rw [upd_ne _ _ hja] at hj
      exact h.adj_lt j x hj

theorem setAdj_B (st : St) (a v : Nat) : B c (setAdj st a v) = B c st := rfl

theorem setAdj_A (st : St) (a v : Nat) : A c (setAdj st a v) = upd (A c st) a (B c st v) := by
  funext j
  by_cases hja : j = a
  · rw [hja, upd_same]
    simp only [A, setAdj_adj, upd_same]
    rfl
  · rw [upd_ne _ _ hja]
    simp only [A, setAdj_adj, upd_ne _ _ hja]
    rfl

theorem accum_step {st : St} (h : WfSt c st) {a cv k : Nat} (hc : cv < st.next) (ha : a < k) :
    WfSt c (accum st a cv) ∧ st.next ≤ (accum st a cv).next ∧
    (∀ x, x < st.next → B c (accum st a cv) x = B c st x) ∧
    S c k (A c (accum st a cv)) = S c k (A c st) + dot (c.shp a) (B c st cv) (c.D a) := by
  cases hp : st.adj a with
  | none =>
    have e : accum st a cv = setAdj st a cv := by simp only [accum, hp]
    have ez : A c st a = tzero := by simp only [A, hp]
    rw [e]
    refine ⟨setAdj_wf c h hc, Nat.le_refl _, fun _ _ => rfl, ?_⟩
    rw [setAdj_A, ← S_upd c ha, ez, tadd_tzero_left]
  | some p =>
    have e : accum st a cv = setAdj (push st (.add p cv)) a st.next := by simp only [accum, hp]
    have ep : A c st a = B c st p := by simp only [A, hp]
    rw [e]
    refine ⟨setAdj_wf c (push_wf c h _) (Nat.lt_succ_self _), Nat.le_succ _,
      fun x hx => push_keep c h _ hx, ?_⟩
    rw [setAdj_A, push_A c h, push_val c h, ← S_upd c ha, ep]
    rfl

/-! ## One instruction -/

/--
The emitted vector-Jacobian product of one instruction is the adjoint of its tangent: the sum over the values below
`k` grows by `⟨adjoint of k, tangent of k⟩`.
-/
theorem vjp_spec {st : St} (h : WfSt c st) {g k : Nat} {op : Op} (hg : g < st.next) (hk : k < c.N)
    (hok : opOk c.shp k op = true) (hE : c.E k = evalOp c.F c.E op) (hD : c.D k = tanOp c.F c.E c.D op) :
    WfSt c (vjp c.shp k st g op) ∧
    S c k (A c (vjp c.shp k st g op)) = S c k (A c st) + dot (c.shp k) (B c st g) (c.D k) := by
  cases op with
  | add a b =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hb⟩, hsa⟩, hsb⟩ := hok
    simp only [vjp]
    obtain ⟨w1, l1, k1, s1⟩ := accum_step c h (a := a) (cv := g) (k := k) hg ha
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := b) (cv := g) (k := k) (Nat.lt_of_lt_of_le hg l1) hb
    refine ⟨w2, ?_⟩
    rw [s2, s1, k1 g hg, hD]
    simp only [tanOp]
    rw [dot_add_right, hsa, hsb, radd_assoc]
  | sub a b =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hb⟩, hsa⟩, hsb⟩ := hok
    simp only [vjp]
    obtain ⟨w1, l1, k1, s1⟩ := accum_step c h (a := a) (cv := g) (k := k) hg ha
    have w2 := push_wf c w1 (.neg g)
    have v2 : B c (push (accum st a g) (.neg g)) (accum st a g).next = tneg (B c st g) := by
      rw [push_val c w1]; simp only [evalOp]; rw [k1 g hg]
    obtain ⟨w3, _, _, s3⟩ := accum_step c w2 (a := b) (cv := (accum st a g).next) (k := k)
      (Nat.lt_succ_self _) hb
    refine ⟨w3, ?_⟩
    rw [s3, push_A c w1, s1, v2, hD]
    simp only [tanOp]
    rw [dot_add_right, dot_neg, hsa, hsb, radd_assoc]
  | mul a b =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hb⟩, hsa⟩, hsb⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.mul g b)
    have v1 : B c (push st (.mul g b)) st.next = tmul (B c st g) (c.E b) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st (Nat.lt_trans hb hk)]
    obtain ⟨w2, _, k2, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    have w3 := push_wf c w2 (.mul g a)
    have v3 : B c (push (accum (push st (.mul g b)) a st.next) (.mul g a))
        (accum (push st (.mul g b)) a st.next).next = tmul (B c st g) (c.E a) := by
      rw [push_val c w2]; simp only [evalOp]
      rw [B_fwd c _ (Nat.lt_trans ha hk), k2 g (Nat.lt_succ_of_lt hg), push_keep c h _ hg]
    obtain ⟨w4, _, _, s4⟩ := accum_step c w3 (a := b)
      (cv := (accum (push st (.mul g b)) a st.next).next) (k := k) (Nat.lt_succ_self _) hb
    refine ⟨w4, ?_⟩
    rw [s4, push_A c w2, s2, push_A c h, v3, v1, hD]
    simp only [tanOp]
    rw [dot_add_right, dot_mul_right, dot_mul_left, hsa, hsb, radd_assoc]
  | neg a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.neg g)
    have v1 : B c (push st (.neg g)) st.next = tneg (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [dot_neg, hsa]
  | ident a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    obtain ⟨w1, _, _, s1⟩ := accum_step c h (a := a) (cv := g) (k := k) hg ha
    refine ⟨w1, ?_⟩
    rw [s1, hD]
    simp only [tanOp]
    rw [hsa]
  | exp a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.mul g k)
    have v1 : B c (push st (.mul g k)) st.next = tmul (B c st g) (c.E k) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st hk]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD, hE]
    simp only [tanOp, evalOp]
    rw [dot_mul_left, hsa]
  | tanh a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.mul k k)
    have v1 : B c (push st (.mul k k)) st.next = tmul (c.E k) (c.E k) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st hk]
    have w2 := push_wf c w1 (.mul g st.next)
    have v2 : B c (push (push st (.mul k k)) (.mul g st.next)) (push st (.mul k k)).next
        = tmul (B c st g) (tmul (c.E k) (c.E k)) := by
      rw [push_val c w1]; simp only [evalOp]
      rw [v1, push_keep c h _ hg]
    have w3 := push_wf c w2 (.sub g (push st (.mul k k)).next)
    have v3 : B c (push (push (push st (.mul k k)) (.mul g st.next)) (.sub g (push st (.mul k k)).next))
        (push (push st (.mul k k)) (.mul g st.next)).next
        = tadd (B c st g) (tneg (tmul (B c st g) (tmul (c.E k) (c.E k)))) := by
      rw [push_val c w2]; simp only [evalOp]
      rw [v2, push_keep c w1 _ (Nat.lt_succ_of_lt hg), push_keep c h _ hg]
    obtain ⟨w4, _, _, s4⟩ := accum_step c w3 (a := a)
      (cv := (push (push st (.mul k k)) (.mul g st.next)).next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w4, ?_⟩
    rw [s4, push_A c w2, push_A c w1, push_A c h, v3, hD, hE]
    simp only [tanOp, evalOp]
    rw [dot_tanh, hsa]
  | sigmoid a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.mul g k)
    have v1 : B c (push st (.mul g k)) st.next = tmul (B c st g) (c.E k) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st hk]
    have w2 := push_wf c w1 (.mul st.next k)
    have v2 : B c (push (push st (.mul g k)) (.mul st.next k)) (push st (.mul g k)).next
        = tmul (tmul (B c st g) (c.E k)) (c.E k) := by
      rw [push_val c w1]; simp only [evalOp]
      rw [v1, B_fwd c _ hk]
    have w3 := push_wf c w2 (.sub st.next (push st (.mul g k)).next)
    have v3 : B c (push (push (push st (.mul g k)) (.mul st.next k)) (.sub st.next (push st (.mul g k)).next))
        (push (push st (.mul g k)) (.mul st.next k)).next
        = tadd (tmul (B c st g) (c.E k)) (tneg (tmul (tmul (B c st g) (c.E k)) (c.E k))) := by
      rw [push_val c w2]; simp only [evalOp]
      rw [v2, push_keep c w1 _ (Nat.lt_succ_self _), v1]
    obtain ⟨w4, _, _, s4⟩ := accum_step c w3 (a := a)
      (cv := (push (push st (.mul g k)) (.mul st.next k)).next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w4, ?_⟩
    rw [s4, push_A c w2, push_A c w1, push_A c h, v3, hD, hE]
    simp only [tanOp, evalOp]
    rw [dot_sigmoid, hsa]
  | relu a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.sign k)
    have v1 : B c (push st (.sign k)) st.next = tmap c.F.sign (c.E k) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st hk]
    have w2 := push_wf c w1 (.mul g st.next)
    have v2 : B c (push (push st (.sign k)) (.mul g st.next)) (push st (.sign k)).next
        = tmul (B c st g) (tmap c.F.sign (c.E k)) := by
      rw [push_val c w1]; simp only [evalOp]
      rw [v1, push_keep c h _ hg]
    obtain ⟨w3, _, _, s3⟩ := accum_step c w2 (a := a) (cv := (push st (.sign k)).next) (k := k)
      (Nat.lt_succ_self _) ha
    refine ⟨w3, ?_⟩
    rw [s3, push_A c w1, push_A c h, v2, hD, hE]
    simp only [tanOp, evalOp]
    rw [dot_mul_left, hsa]
  | sign a =>
    simp only [vjp]
    refine ⟨h, ?_⟩
    rw [hD]
    simp only [tanOp]
    rw [dot_zero_right, radd_zero]
  | ones s =>
    simp only [vjp]
    refine ⟨h, ?_⟩
    rw [hD]
    simp only [tanOp]
    rw [dot_zero_right, radd_zero]
  | matmul kk a b =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨ha, hb⟩, hm⟩ := hok
    split at hm
    next m cc hs =>
      simp only [Bool.and_eq_true, decide_eq_true_eq] at hm
      obtain ⟨hsa, hsb⟩ := hm
      simp only [vjp, hs]
      have w1 := push_wf c h (.transpose b)
      have v1 : B c (push st (.transpose b)) st.next = ttranspose (c.E b) := by
        rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st (Nat.lt_trans hb hk)]
      have w2 := push_wf c w1 (.matmul cc g st.next)
      have v2 : B c (push (push st (.transpose b)) (.matmul cc g st.next)) (push st (.transpose b)).next
          = tmatmul cc (B c st g) (ttranspose (c.E b)) := by
        rw [push_val c w1]; simp only [evalOp]
        rw [v1, push_keep c h _ hg]
      obtain ⟨w3, l3, k3, s3⟩ := accum_step c w2 (a := a) (cv := (push st (.transpose b)).next) (k := k)
        (Nat.lt_succ_self _) ha
      have hg2 : g < (push (push st (.transpose b)) (.matmul cc g st.next)).next :=
        Nat.lt_succ_of_lt (Nat.lt_succ_of_lt hg)
      have hg3 := Nat.lt_of_lt_of_le hg2 l3
      have w4 := push_wf c w3 (.transpose a)
      have v4 : B c (push (accum (push (push st (.transpose b)) (.matmul cc g st.next)) a
              (push st (.transpose b)).next) (.transpose a))
          (accum (push (push st (.transpose b)) (.matmul cc g st.next)) a
              (push st (.transpose b)).next).next = ttranspose (c.E a) := by
        rw [push_val c w3]; simp only [evalOp]; rw [B_fwd c _ (Nat.lt_trans ha hk)]
      have w5 := push_wf c w4 (.matmul m
        (accum (push (push st (.transpose b)) (.matmul cc g st.next)) a (push st (.transpose b)).next).next g)
      have v5 : B c (push (push (accum (push (push st (.transpose b)) (.matmul cc g st.next)) a
                (push st (.transpose b)).next) (.transpose a))
              (.matmul m (accum (push (push st (.transpose b)) (.matmul cc g st.next)) a
                (push st (.transpose b)).next).next g))
            (push (accum (push (push st (.transpose b)) (.matmul cc g st.next)) a
                (push st (.transpose b)).next) (.transpose a)).next
          = tmatmul m (ttranspose (c.E a)) (B c st g) := by
        rw [push_val c w4]; simp only [evalOp]
        rw [v4, push_keep c w3 _ hg3, k3 g hg2, push_keep c w1 _ (Nat.lt_succ_of_lt hg),
          push_keep c h _ hg]
      obtain ⟨w6, _, _, s6⟩ := accum_step c w5 (a := b)
        (cv := (push (accum (push (push st (.transpose b)) (.matmul cc g st.next)) a
                (push st (.transpose b)).next) (.transpose a)).next) (k := k) (Nat.lt_succ_self _) hb
      refine ⟨w6, ?_⟩
      rw [s6, push_A c w4, push_A c w3, s3, push_A c w1, push_A c h, v5, v2, hD]
      simp only [tanOp]
      rw [dot_add_right, dot_matmul_left, dot_matmul_right, hsa, hsb, radd_assoc]
    next => exact absurd hm (by decide)
  | transpose a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hm⟩ := hok
    split at hm
    next cc m hs =>
      simp only [decide_eq_true_eq] at hm
      simp only [vjp]
      have w1 := push_wf c h (.transpose g)
      have v1 : B c (push st (.transpose g)) st.next = ttranspose (B c st g) := by
        rw [push_val c h]; simp only [evalOp]
      obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
      refine ⟨w2, ?_⟩
      rw [s2, push_A c h, v1, hD]
      simp only [tanOp]
      rw [hs, hm, dot_transpose]
    next => exact absurd hm (by decide)
  | div a b =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hb⟩, hsa⟩, hsb⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.div g b)
    have v1 : B c (push st (.div g b)) st.next = tmul (B c st g) (tmap c.F.recip (c.E b)) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st (Nat.lt_trans hb hk)]
    obtain ⟨w2, _, k2, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    have w3 := push_wf c w2 (.mul st.next k)
    have v3 : B c (push (accum (push st (.div g b)) a st.next) (.mul st.next k))
        (accum (push st (.div g b)) a st.next).next
        = tmul (tmul (B c st g) (tmap c.F.recip (c.E b))) (c.E k) := by
      rw [push_val c w2]; simp only [evalOp]
      rw [B_fwd c _ hk, k2 st.next (Nat.lt_succ_self _), v1]
    have w4 := push_wf c w3 (.neg (accum (push st (.div g b)) a st.next).next)
    have v4 : B c (push (push (accum (push st (.div g b)) a st.next) (.mul st.next k))
          (.neg (accum (push st (.div g b)) a st.next).next))
        (push (accum (push st (.div g b)) a st.next) (.mul st.next k)).next
        = tneg (tmul (tmul (B c st g) (tmap c.F.recip (c.E b))) (c.E k)) := by
      rw [push_val c w3]; simp only [evalOp]; rw [v3]
    obtain ⟨w5, _, _, s5⟩ := accum_step c w4 (a := b)
      (cv := (push (accum (push st (.div g b)) a st.next) (.mul st.next k)).next) (k := k)
      (Nat.lt_succ_self _) hb
    refine ⟨w5, ?_⟩
    rw [s5, push_A c w3, push_A c w2, s2, push_A c h, v4, v1, hD, hE]
    simp only [tanOp, evalOp]
    rw [dot_div, hsa, hsb, radd_assoc]
  | recip a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.mul k k)
    have v1 : B c (push st (.mul k k)) st.next = tmul (c.E k) (c.E k) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st hk]
    have w2 := push_wf c w1 (.mul g st.next)
    have v2 : B c (push (push st (.mul k k)) (.mul g st.next)) (push st (.mul k k)).next
        = tmul (B c st g) (tmul (c.E k) (c.E k)) := by
      rw [push_val c w1]; simp only [evalOp]
      rw [v1, push_keep c h _ hg]
    have w3 := push_wf c w2 (.neg (push st (.mul k k)).next)
    have v3 : B c (push (push (push st (.mul k k)) (.mul g st.next)) (.neg (push st (.mul k k)).next))
        (push (push st (.mul k k)) (.mul g st.next)).next
        = tneg (tmul (B c st g) (tmul (c.E k) (c.E k))) := by
      rw [push_val c w2]; simp only [evalOp]; rw [v2]
    obtain ⟨w4, _, _, s4⟩ := accum_step c w3 (a := a)
      (cv := (push (push st (.mul k k)) (.mul g st.next)).next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w4, ?_⟩
    rw [s4, push_A c w2, push_A c w1, push_A c h, v3, hD, hE]
    simp only [tanOp, evalOp]
    rw [dot_recip, hsa]
  | sqrt a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.add k k)
    have v1 : B c (push st (.add k k)) st.next = tadd (c.E k) (c.E k) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st hk]
    have w2 := push_wf c w1 (.div g st.next)
    have v2 : B c (push (push st (.add k k)) (.div g st.next)) (push st (.add k k)).next
        = tmul (B c st g) (tmap c.F.recip (tadd (c.E k) (c.E k))) := by
      rw [push_val c w1]; simp only [evalOp]
      rw [v1, push_keep c h _ hg]
    obtain ⟨w3, _, _, s3⟩ := accum_step c w2 (a := a) (cv := (push st (.add k k)).next) (k := k)
      (Nat.lt_succ_self _) ha
    refine ⟨w3, ?_⟩
    rw [s3, push_A c w1, push_A c h, v2, hD, hE]
    simp only [tanOp, evalOp]
    rw [dot_mul_left, hsa]
  | log a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.div g a)
    have v1 : B c (push st (.div g a)) st.next = tmul (B c st g) (tmap c.F.recip (c.E a)) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st (Nat.lt_trans ha hk)]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [dot_mul_left, hsa]
  | expand pre sa t a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hsa⟩, hsn⟩, hb⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.sumTo pre sa t g)
    have v1 : B c (push st (.sumTo pre sa t g)) st.next = tsumTo pre sa t (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [hsn, hsa, dot_expand pre sa t hb]
  | sumTo pre sa t a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hsa⟩, hsn⟩, hb⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.expand pre sa t g)
    have v1 : B c (push st (.expand pre sa t g)) st.next = texpand pre sa (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [hsn, hsa, dot_sumTo pre sa t hb]
  | konst id s =>
    simp only [vjp]
    refine ⟨h, ?_⟩
    rw [hD]
    simp only [tanOp]
    rw [dot_zero_right, radd_zero]
  | squeeze m a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hs⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.unsqueeze m g)
    have v1 : B c (push st (.unsqueeze m g)) st.next = tunsqueeze m (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [dot_squeeze m (c.shp a) (c.shp k) hs]
  | unsqueeze m a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hs⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.squeeze m g)
    have v1 : B c (push st (.squeeze m g)) st.next = tsqueeze m (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [dot_unsqueeze m (c.shp k) (c.shp a) hs]
  | btranspose bs m cc a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨ha, hsa⟩, hsn⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.btranspose bs cc m g)
    have v1 : B c (push st (.btranspose bs cc m g)) st.next = tbtranspose bs (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [hsn, hsa, dot_btranspose]
  | softmax sa t a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hsa⟩, hsn⟩, hb⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.mul g k)
    have v1 : B c (push st (.mul g k)) st.next = tmul (B c st g) (c.E k) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st hk]
    have w2 := push_wf c w1 (.sumTo [] sa t st.next)
    have v2 : B c (push (push st (.mul g k)) (.sumTo [] sa t st.next)) (push st (.mul g k)).next = tsumTo [] sa t (tmul (B c st g) (c.E k)) := by
      rw [push_val c w1]; simp only [evalOp]; rw [v1]
    have w3 := push_wf c w2 (.expand [] sa t (push st (.mul g k)).next)
    have v3 : B c (push (push (push st (.mul g k)) (.sumTo [] sa t st.next)) (.expand [] sa t (push st (.mul g k)).next)) (push (push st (.mul g k)) (.sumTo [] sa t st.next)).next = texpand [] sa (tsumTo [] sa t (tmul (B c st g) (c.E k))) := by
      rw [push_val c w2]; simp only [evalOp]; rw [v2]
    have w4 := push_wf c w3 (.sub g (push (push st (.mul g k)) (.sumTo [] sa t st.next)).next)
    have v4 : B c (push (push (push (push st (.mul g k)) (.sumTo [] sa t st.next)) (.expand [] sa t (push st (.mul g k)).next)) (.sub g (push (push st (.mul g k)) (.sumTo [] sa t st.next)).next)) (push (push (push st (.mul g k)) (.sumTo [] sa t st.next)) (.expand [] sa t (push st (.mul g k)).next)).next = tadd (B c st g) (tneg (texpand [] sa (tsumTo [] sa t (tmul (B c st g) (c.E k))))) := by
      rw [push_val c w3]; simp only [evalOp]
      rw [v3, push_keep c w2 _ (Nat.lt_succ_of_lt (Nat.lt_succ_of_lt hg)),
        push_keep c w1 _ (Nat.lt_succ_of_lt hg), push_keep c h _ hg]
    have w5 := push_wf c w4 (.mul k (push (push (push st (.mul g k)) (.sumTo [] sa t st.next)) (.expand [] sa t (push st (.mul g k)).next)).next)
    have v5 : B c (push (push (push (push (push st (.mul g k)) (.sumTo [] sa t st.next)) (.expand [] sa t (push st (.mul g k)).next)) (.sub g (push (push st (.mul g k)) (.sumTo [] sa t st.next)).next)) (.mul k (push (push (push st (.mul g k)) (.sumTo [] sa t st.next)) (.expand [] sa t (push st (.mul g k)).next)).next)) (push (push (push (push st (.mul g k)) (.sumTo [] sa t st.next)) (.expand [] sa t (push st (.mul g k)).next)) (.sub g (push (push st (.mul g k)) (.sumTo [] sa t st.next)).next)).next = tmul (c.E k) (tadd (B c st g) (tneg (texpand [] sa (tsumTo [] sa t (tmul (B c st g) (c.E k)))))) := by
      rw [push_val c w4]; simp only [evalOp]; rw [v4, B_fwd c _ hk]
    obtain ⟨w6, _, _, s6⟩ := accum_step c w5 (a := a) (cv := (push (push (push (push st (.mul g k)) (.sumTo [] sa t st.next)) (.expand [] sa t (push st (.mul g k)).next)) (.sub g (push (push st (.mul g k)) (.sumTo [] sa t st.next)).next)).next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w6, ?_⟩
    rw [s6, push_A c w4, push_A c w3, push_A c w2, push_A c w1, push_A c h, v5, hD, hE]
    simp only [tanOp, evalOp]
    rw [hsn, hsa, dot_softmax sa t hb]
  | logsoftmax sa t a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hsa⟩, hsn⟩, hb⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.sumTo [] sa t g)
    have v1 : B c (push st (.sumTo [] sa t g)) st.next = tsumTo [] sa t (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    have w2 := push_wf c w1 (.expand [] sa t st.next)
    have v2 : B c (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)) (push st (.sumTo [] sa t g)).next = texpand [] sa (tsumTo [] sa t (B c st g)) := by
      rw [push_val c w1]; simp only [evalOp]; rw [v1]
    have w3 := push_wf c w2 (.exp k)
    have v3 : B c (push (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)) (.exp k)) (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)).next = tmap c.F.exp (c.E k) := by
      rw [push_val c w2]; simp only [evalOp]; rw [B_fwd c _ hk]
    have w4 := push_wf c w3 (.mul (push st (.sumTo [] sa t g)).next (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)).next)
    have v4 : B c (push (push (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)) (.exp k)) (.mul (push st (.sumTo [] sa t g)).next (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)).next)) (push (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)) (.exp k)).next = tmul (texpand [] sa (tsumTo [] sa t (B c st g))) (tmap c.F.exp (c.E k)) := by
      rw [push_val c w3]; simp only [evalOp]
      rw [v3, push_keep c w2 _ (Nat.lt_succ_self _), v2]
    have w5 := push_wf c w4 (.sub g (push (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)) (.exp k)).next)
    have v5 : B c (push (push (push (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)) (.exp k)) (.mul (push st (.sumTo [] sa t g)).next (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)).next)) (.sub g (push (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)) (.exp k)).next)) (push (push (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)) (.exp k)) (.mul (push st (.sumTo [] sa t g)).next (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)).next)).next
        = tadd (B c st g) (tneg (tmul (texpand [] sa (tsumTo [] sa t (B c st g))) (tmap c.F.exp (c.E k)))) := by
      rw [push_val c w4]; simp only [evalOp]
      rw [v4, push_keep c w3 _ (Nat.lt_succ_of_lt (Nat.lt_succ_of_lt (Nat.lt_succ_of_lt hg))),
        push_keep c w2 _ (Nat.lt_succ_of_lt (Nat.lt_succ_of_lt hg)),
        push_keep c w1 _ (Nat.lt_succ_of_lt hg), push_keep c h _ hg]
    obtain ⟨w6, _, _, s6⟩ := accum_step c w5 (a := a) (cv := (push (push (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)) (.exp k)) (.mul (push st (.sumTo [] sa t g)).next (push (push st (.sumTo [] sa t g)) (.expand [] sa t st.next)).next)).next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w6, ?_⟩
    rw [s6, push_A c w4, push_A c w3, push_A c w2, push_A c w1, push_A c h, v5, hD, hE]
    simp only [tanOp, evalOp]
    rw [hsn, hsa, dot_logsoftmax sa t hb]
  | bmatmul bs m kk cc a b =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨⟨ha, hb⟩, hsa⟩, hsb⟩, hsn⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.btranspose bs kk cc b)
    have v1 : B c (push st (.btranspose bs kk cc b)) st.next = tbtranspose bs (c.E b) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st (Nat.lt_trans hb hk)]
    have w2 := push_wf c w1 (.bmatmul bs m cc kk g st.next)
    have v2 : B c (push (push st (.btranspose bs kk cc b)) (.bmatmul bs m cc kk g st.next)) (push st (.btranspose bs kk cc b)).next = tbmatmul bs cc (B c st g) (tbtranspose bs (c.E b)) := by
      rw [push_val c w1]; simp only [evalOp]
      rw [v1, push_keep c h _ hg]
    obtain ⟨w3, l3, k3, s3⟩ := accum_step c w2 (a := a) (cv := (push st (.btranspose bs kk cc b)).next) (k := k) (Nat.lt_succ_self _) ha
    have hg2 : g < (push (push st (.btranspose bs kk cc b)) (.bmatmul bs m cc kk g st.next)).next := Nat.lt_succ_of_lt (Nat.lt_succ_of_lt hg)
    have hg3 := Nat.lt_of_lt_of_le hg2 l3
    have w4 := push_wf c w3 (.btranspose bs m kk a)
    have v4 : B c (push (accum (push (push st (.btranspose bs kk cc b)) (.bmatmul bs m cc kk g st.next)) a (push st (.btranspose bs kk cc b)).next) (.btranspose bs m kk a)) (accum (push (push st (.btranspose bs kk cc b)) (.bmatmul bs m cc kk g st.next)) a (push st (.btranspose bs kk cc b)).next).next = tbtranspose bs (c.E a) := by
      rw [push_val c w3]; simp only [evalOp]; rw [B_fwd c _ (Nat.lt_trans ha hk)]
    have w5 := push_wf c w4 (.bmatmul bs kk m cc (accum (push (push st (.btranspose bs kk cc b)) (.bmatmul bs m cc kk g st.next)) a (push st (.btranspose bs kk cc b)).next).next g)
    have v5 : B c (push (push (accum (push (push st (.btranspose bs kk cc b)) (.bmatmul bs m cc kk g st.next)) a (push st (.btranspose bs kk cc b)).next) (.btranspose bs m kk a)) (.bmatmul bs kk m cc (accum (push (push st (.btranspose bs kk cc b)) (.bmatmul bs m cc kk g st.next)) a (push st (.btranspose bs kk cc b)).next).next g)) (push (accum (push (push st (.btranspose bs kk cc b)) (.bmatmul bs m cc kk g st.next)) a (push st (.btranspose bs kk cc b)).next) (.btranspose bs m kk a)).next = tbmatmul bs m (tbtranspose bs (c.E a)) (B c st g) := by
      rw [push_val c w4]; simp only [evalOp]
      rw [v4, push_keep c w3 _ hg3, k3 g hg2, push_keep c w1 _ (Nat.lt_succ_of_lt hg), push_keep c h _ hg]
    obtain ⟨w6, _, _, s6⟩ := accum_step c w5 (a := b) (cv := (push (accum (push (push st (.btranspose bs kk cc b)) (.bmatmul bs m cc kk g st.next)) a (push st (.btranspose bs kk cc b)).next) (.btranspose bs m kk a)).next) (k := k) (Nat.lt_succ_self _) hb
    refine ⟨w6, ?_⟩
    rw [s6, push_A c w4, push_A c w3, s3, push_A c w1, push_A c h, v5, v2, hD]
    simp only [tanOp]
    rw [hsn, dot_add_right, dot_bmatmul_left, dot_bmatmul_right, hsa, hsb, radd_assoc]
  | reshape s s' a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hsa⟩, hsn⟩, hx⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.reshape s' s g)
    have v1 : B c (push st (.reshape s' s g)) st.next = treshape s' s (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [hsn, hsa, dot_reshape s s' hx]
  | take bs n0 tb a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hsa⟩, hsn⟩, hx⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.put bs n0 tb g)
    have v1 : B c (push st (.put bs n0 tb g)) st.next = tput bs tb (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [hsn, hsa, dot_take bs n0 tb hx]
  | put bs n0 tb a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hsa⟩, hsn⟩, hx⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.take bs n0 tb g)
    have v1 : B c (push st (.take bs n0 tb g)) st.next = ttake bs tb (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [hsn, hsa, dot_put bs n0 tb hx]
  | drop bs m n0 b e post a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hsa⟩, hsn⟩, hx⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.pad bs m n0 b e post g)
    have v1 : B c (push st (.pad bs m n0 b e post g)) st.next = tpad bs b n0 (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [hsn, hsa, hx, dot_drop bs b n0 e post]
  | pad bs m n0 b e post a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hsa⟩, hsn⟩, hx⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.drop bs m n0 b e post g)
    have v1 : B c (push st (.drop bs m n0 b e post g)) st.next = tdrop bs b (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨w2, _, _, s2⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w2, ?_⟩
    rw [s2, push_A c h, v1, hD]
    simp only [tanOp]
    rw [hsn, hsa, hx, dot_pad bs b n0 e post]
  | rmaxsel sa t a y =>
    simp only [vjp]
    refine ⟨h, ?_⟩
    rw [hD]
    simp only [tanOp]
    rw [dot_zero_right, radd_zero]
  | rmax sa t a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨⟨⟨ha, hsa⟩, hsn⟩, hb⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.rmaxsel sa t a k)
    have v1 : B c (push st (.rmaxsel sa t a k)) st.next = c.F.rmaxsel sa t (c.E a) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st (Nat.lt_trans ha hk)]
    have w2 := push_wf c w1 (.expand [] sa t g)
    have v2 : B c (push (push st (.rmaxsel sa t a k)) (.expand [] sa t g)) (push st (.rmaxsel sa t a k)).next
        = texpand [] sa (B c st g) := by
      rw [push_val c w1]; simp only [evalOp]; rw [push_keep c h _ hg]
    have w3 := push_wf c w2 (.mul (push st (.rmaxsel sa t a k)).next st.next)
    have v3 : B c (push (push (push st (.rmaxsel sa t a k)) (.expand [] sa t g))
          (.mul (push st (.rmaxsel sa t a k)).next st.next))
        (push (push st (.rmaxsel sa t a k)) (.expand [] sa t g)).next
        = tmul (texpand [] sa (B c st g)) (c.F.rmaxsel sa t (c.E a)) := by
      rw [push_val c w2]; simp only [evalOp]
      rw [v2, push_keep c w1 _ (Nat.lt_succ_self _), v1]
    obtain ⟨w4, _, _, s4⟩ := accum_step c w3 (a := a)
      (cv := (push (push st (.rmaxsel sa t a k)) (.expand [] sa t g)).next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨w4, ?_⟩
    rw [s4, push_A c w2, push_A c w1, push_A c h, v3, hD]
    simp only [tanOp]
    have e := dot_sumTo [] sa t hb (B c st g) (tmul (c.F.rmaxsel sa t (c.E a)) (c.D a))
    rw [List.nil_append] at e
    rw [hsn, hsa, e, dot_mul_left]
  | abs a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.sign a)
    have v1 : B c (push st (.sign a)) st.next = tmap c.F.sign (c.E a) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st (Nat.lt_trans ha hk)]
    have w2 := push_wf c w1 (.mul g st.next)
    have v2 : B c (push (push st (.sign a)) (.mul g st.next)) (push st (.sign a)).next = tmul (B c st g) (tmap c.F.sign (c.E a)) := by
      rw [push_val c w1]; simp only [evalOp]; rw [v1, push_keep c h _ hg]
    obtain ⟨wf, _, _, sf⟩ := accum_step c w2 (a := a) (cv := (push st (.sign a)).next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨wf, ?_⟩
    rw [sf, push_A c w1, push_A c h, v2, hD]
    simp only [tanOp, evalOp]
    rw [dot_mul_left, hsa]
  | erf kid a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.mul a a)
    have v1 : B c (push st (.mul a a)) st.next = tmul (c.E a) (c.E a) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st (Nat.lt_trans ha hk)]
    have w2 := push_wf c w1 (.neg st.next)
    have v2 : B c (push (push st (.mul a a)) (.neg st.next)) (push st (.mul a a)).next = tneg (tmul (c.E a) (c.E a)) := by
      rw [push_val c w1]; simp only [evalOp]; rw [v1]
    have w3 := push_wf c w2 (.exp (push st (.mul a a)).next)
    have v3 : B c (push (push (push st (.mul a a)) (.neg st.next)) (.exp (push st (.mul a a)).next)) (push (push st (.mul a a)) (.neg st.next)).next = tmap c.F.exp (tneg (tmul (c.E a) (c.E a))) := by
      rw [push_val c w2]; simp only [evalOp]; rw [v2]
    have w4 := push_wf c w3 (.scale kid (push (push st (.mul a a)) (.neg st.next)).next)
    have v4 : B c (push (push (push (push st (.mul a a)) (.neg st.next)) (.exp (push st (.mul a a)).next)) (.scale kid (push (push st (.mul a a)) (.neg st.next)).next)) (push (push (push st (.mul a a)) (.neg st.next)) (.exp (push st (.mul a a)).next)).next = tscale (c.F.konst kid) (tmap c.F.exp (tneg (tmul (c.E a) (c.E a)))) := by
      rw [push_val c w3]; simp only [evalOp]; rw [v3]
    have w5 := push_wf c w4 (.mul g (push (push (push st (.mul a a)) (.neg st.next)) (.exp (push st (.mul a a)).next)).next)
    have v5 : B c (push (push (push (push (push st (.mul a a)) (.neg st.next)) (.exp (push st (.mul a a)).next)) (.scale kid (push (push st (.mul a a)) (.neg st.next)).next)) (.mul g (push (push (push st (.mul a a)) (.neg st.next)) (.exp (push st (.mul a a)).next)).next)) (push (push (push (push st (.mul a a)) (.neg st.next)) (.exp (push st (.mul a a)).next)) (.scale kid (push (push st (.mul a a)) (.neg st.next)).next)).next = tmul (B c st g) (tscale (c.F.konst kid) (tmap c.F.exp (tneg (tmul (c.E a) (c.E a))))) := by
      rw [push_val c w4]; simp only [evalOp]; rw [v4, push_keep c w3 _ (Nat.lt_succ_of_lt (Nat.lt_succ_of_lt (Nat.lt_succ_of_lt hg))), push_keep c w2 _ (Nat.lt_succ_of_lt (Nat.lt_succ_of_lt hg)), push_keep c w1 _ (Nat.lt_succ_of_lt hg), push_keep c h _ hg]
    obtain ⟨wf, _, _, sf⟩ := accum_step c w5 (a := a) (cv := (push (push (push (push st (.mul a a)) (.neg st.next)) (.exp (push st (.mul a a)).next)) (.scale kid (push (push st (.mul a a)) (.neg st.next)).next)).next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨wf, ?_⟩
    rw [sf, push_A c w4, push_A c w3, push_A c w2, push_A c w1, push_A c h, v5, hD]
    simp only [tanOp, evalOp]
    rw [dot_mul_left, hsa]
  | softplus a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.neg k)
    have v1 : B c (push st (.neg k)) st.next = tneg (c.E k) := by
      rw [push_val c h]; simp only [evalOp]; rw [B_fwd c st hk]
    have w2 := push_wf c w1 (.exp st.next)
    have v2 : B c (push (push st (.neg k)) (.exp st.next)) (push st (.neg k)).next = tmap c.F.exp (tneg (c.E k)) := by
      rw [push_val c w1]; simp only [evalOp]; rw [v1]
    have w3 := push_wf c w2 (.mul g (push st (.neg k)).next)
    have v3 : B c (push (push (push st (.neg k)) (.exp st.next)) (.mul g (push st (.neg k)).next)) (push (push st (.neg k)) (.exp st.next)).next = tmul (B c st g) (tmap c.F.exp (tneg (c.E k))) := by
      rw [push_val c w2]; simp only [evalOp]; rw [v2, push_keep c w1 _ (Nat.lt_succ_of_lt hg), push_keep c h _ hg]
    have w4 := push_wf c w3 (.sub g (push (push st (.neg k)) (.exp st.next)).next)
    have v4 : B c (push (push (push (push st (.neg k)) (.exp st.next)) (.mul g (push st (.neg k)).next)) (.sub g (push (push st (.neg k)) (.exp st.next)).next)) (push (push (push st (.neg k)) (.exp st.next)) (.mul g (push st (.neg k)).next)).next = tadd (B c st g) (tneg (tmul (B c st g) (tmap c.F.exp (tneg (c.E k))))) := by
      rw [push_val c w3]; simp only [evalOp]; rw [v3, push_keep c w2 _ (Nat.lt_succ_of_lt (Nat.lt_succ_of_lt hg)), push_keep c w1 _ (Nat.lt_succ_of_lt hg), push_keep c h _ hg]
    obtain ⟨wf, _, _, sf⟩ := accum_step c w4 (a := a) (cv := (push (push (push st (.neg k)) (.exp st.next)) (.mul g (push st (.neg k)).next)).next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨wf, ?_⟩
    rw [sf, push_A c w3, push_A c w2, push_A c w1, push_A c h, v4, hD, hE]
    simp only [tanOp, evalOp]
    rw [dot_one_minus, hsa]
  | scale kid a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    have w1 := push_wf c h (.scale kid g)
    have v1 : B c (push st (.scale kid g)) st.next = tscale (c.F.konst kid) (B c st g) := by
      rw [push_val c h]; simp only [evalOp]
    obtain ⟨wf, _, _, sf⟩ := accum_step c w1 (a := a) (cv := st.next) (k := k) (Nat.lt_succ_self _) ha
    refine ⟨wf, ?_⟩
    rw [sf, push_A c h, v1, hD]
    simp only [tanOp, evalOp]
    rw [dot_scale, hsa]
  | shift kid a =>
    simp only [opOk, Bool.and_eq_true, decide_eq_true_eq] at hok
    obtain ⟨ha, hsa⟩ := hok
    simp only [vjp]
    obtain ⟨w1, _, _, s1⟩ := accum_step c h (a := a) (cv := g) (k := k) hg ha
    refine ⟨w1, ?_⟩
    rw [s1, hD]
    simp only [tanOp]
    rw [hsa]

/-! ## The whole sweep -/

theorem stepBack_spec {st : St} (h : WfSt c st) {k : Nat} {op : Op} (hk : k < c.N)
    (hok : opOk c.shp k op = true) (hE : c.E k = evalOp c.F c.E op) (hD : c.D k = tanOp c.F c.E c.D op) :
    WfSt c (stepBack c.shp k op st) ∧
    S c k (A c (stepBack c.shp k op st)) = S c (k + 1) (A c st) := by
  have unfoldS : S c (k + 1) (A c st) = S c k (A c st) + dot (c.shp k) (A c st k) (c.D k) := rfl
  cases hg : st.adj k with
  | none =>
    have e : stepBack c.shp k op st = st := by simp only [stepBack, hg]
    have ez : A c st k = tzero := by simp only [A, hg]
    rw [e, unfoldS, ez, dot_zero_left, radd_zero]
    exact ⟨h, rfl⟩
  | some g =>
    have e : stepBack c.shp k op st = vjp c.shp k st g op := by simp only [stepBack, hg]
    have eg : A c st k = B c st g := by simp only [A, hg]
    obtain ⟨w, s⟩ := vjp_spec c h (h.adj_lt k g hg) hk hok hE hD
    rw [e, unfoldS, eg]
    exact ⟨w, s⟩

theorem bwd_spec (ops : List Op) (n : Nat) {st : St} (h : WfSt c st) (hN : n + ops.length = c.N)
    (hgood : Good c.F c.shp c.E c.D ops n) :
    WfSt c (bwd c.shp ops n st) ∧ S c n (A c (bwd c.shp ops n st)) = S c c.N (A c st) := by
  induction ops generalizing n with
  | nil =>
    simp only [List.length_nil, Nat.add_zero] at hN
    rw [hN]
    exact ⟨h, rfl⟩
  | cons op ops ih =>
    obtain ⟨hok, hE, hD, hrest⟩ := hgood
    simp only [List.length_cons] at hN
    obtain ⟨w, s⟩ := ih (n + 1) (by omega) hrest
    obtain ⟨w', s'⟩ := stepBack_spec c w (k := n) (op := op) (by omega) hok hE hD
    exact ⟨w', by simp only [bwd]; rw [s', s]⟩

/-! ## The theorem -/

theorem A_none {st : St} {j : Nat} (h : st.adj j = none) : A c st j = tzero := by simp only [A, h]

theorem A_some {st : St} {j a : Nat} (h : st.adj j = some a) : A c st j = B c st a := by simp only [A, h]

/--
The gradient of input `j` that `backward` computes: the value its `adj j` names, after running the emitted code on
the forward values and the seed. Zero when the output does not depend on input `j`.
-/
def grad (F : Fns R) (shp : Nat → Shape) (nin : Nat) (ops : List Op) (out : Nat) (env : Nat → T R)
    (seed : T R) (j : Nat) : T R :=
  match (backward shp nin ops out).adj j with
  | some a =>
    run F (backward shp nin ops out).code (nin + ops.length + 1)
      (upd (run F ops nin env) (nin + ops.length) seed) a
  | none => tzero

/--
`backward` computes the transpose of the derivative. For a shape-checked program `ops` over `nin` inputs, any input
values `env`, any seed and any input tangents `denv`, the gradients pair with the input tangents exactly as the seed
pairs with the tangent of the output.
-/
theorem backward_correct (F : Fns R) (shp : Nat → Shape) (nin : Nat) (ops : List Op) (out : Nat)
    (hwf : wfProg shp ops nin = true) (hout : out < nin + ops.length)
    (env denv : Nat → T R) (seed : T R) :
    sum nin (fun j => dot (shp j) (grad F shp nin ops out env seed j) (denv j))
      = dot (shp out) seed (runT F ops nin env denv out) := by
  let c : Ctx R :=
    { F := F, shp := shp, N := nin + ops.length, E := run F ops nin env,
      D := runT F ops nin env denv, seed := seed }
  let st0 : St := initSt (nin + ops.length) out
  have adj0 : st0.adj = upd (fun _ => (none : Option Nat)) out (some (nin + ops.length)) := initSt_adj _ _
  have w0 : WfSt c st0 := by
    refine ⟨rfl, ?_⟩
    intro j a hj
    show a < nin + ops.length + 1
    by_cases hjo : j = out
    · have e : st0.adj j = some (nin + ops.length) := by
        rw [hjo, adj0]
        exact upd_same _ _ _
      rw [e] at hj
      cases hj
      exact Nat.lt_succ_self _
    · have e : st0.adj j = none := by
        rw [adj0]
        exact upd_ne _ _ hjo
      rw [e] at hj
      cases hj
  have hgood : Good c.F c.shp c.E c.D ops nin := good_run F shp ops nin env denv hwf
  obtain ⟨_, s⟩ := bwd_spec c ops nin w0 rfl hgood
  have s0 : S c c.N (A c st0) = dot (shp out) seed (c.D out) := by
    have hz : sum c.N (fun _ => (0 : R)) + dot (shp out) seed (c.D out) = dot (shp out) seed (c.D out) := by
      rw [sum_zero, rzero_add]
    rw [← hz]
    unfold S
    apply sum_update hout
    · intro j hj
      have e : A c st0 j = tzero := by
        have e' : st0.adj j = none := by
          rw [adj0]
          exact upd_ne _ _ hj
        exact A_none c e'
      rw [e, dot_zero_left]
    · have e : A c st0 out = seed := by
        have e' : st0.adj out = some c.N := by
          rw [adj0]
          exact upd_same _ _ _
        exact (A_some c e').trans (B_seed c st0)
      rw [e, rzero_add]
  have lhs : sum nin (fun j => dot (shp j) (grad F shp nin ops out env seed j) (denv j))
      = S c nin (A c (bwd shp ops nin st0)) := by
    unfold S
    apply sum_congr
    intro j hj
    have ed : c.D j = denv j := runT_lt F ops nin env denv hj
    rw [ed]
    rfl
  rw [lhs, s, s0]

end Nfcxx.Autograd
