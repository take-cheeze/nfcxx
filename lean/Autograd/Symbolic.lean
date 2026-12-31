import Autograd.Correct

/-!
Symbolic dimensions: a program whose shapes mention sizes only known when it runs (a batch size `N`).

`backward` never computes with a dimension. It copies the shapes it finds in the instructions into the ones it
emits, and the one place it looks at a shape (`matmul`) only asks whether it has two entries. So it commutes with any
renaming of dimensions (`backward_mapDims`), and a symbolic program can be differentiated as it stands, with each
symbolic size standing in the shapes as a number that means nothing: a *code*. Substituting the sizes of a particular
run afterwards gives exactly what `backward` gives for that run's program.

What is left is the shape check, which does compute: `wfProg` must hold for every run. `wfProgS` is a check on the
coded program that implies it (`wfProgS_sound`). Codes below a bound `B` are the numbers they are; a code from `B` up
stands for a monomial `c * x1 * ... * xk` in the sizes `x`, given by a table `mono`. Equalities of shapes carry over
to any substitution, "this size is 1" carries over because 1 is below `B`, an index table needs its axis to be a
number below `B`, and the one arithmetic condition (a reshape keeps the number of entries) is checked on the
monomials.

`backward_correct_sym` puts the three together: for every assignment `ρ` of sizes, the gradient program printed for
the coded program, with the sizes substituted, satisfies `backward_correct` for the program of that run.
-/

namespace Nfcxx.Autograd

/-- The instruction with every dimension renamed by `f`. Value numbers, masks and index tables stay. -/
def Op.mapDims (f : Nat → Nat) : Op → Op
  | .add a b => .add a b
  | .sub a b => .sub a b
  | .mul a b => .mul a b
  | .neg a => .neg a
  | .ident a => .ident a
  | .exp a => .exp a
  | .tanh a => .tanh a
  | .sigmoid a => .sigmoid a
  | .relu a => .relu a
  | .sign a => .sign a
  | .ones s => .ones (s.map f)
  | .matmul k a b => .matmul (f k) a b
  | .transpose a => .transpose a
  | .div a b => .div a b
  | .recip a => .recip a
  | .sqrt a => .sqrt a
  | .log a => .log a
  | .expand pre sa t a => .expand (pre.map f) (sa.map f) (t.map f) a
  | .sumTo pre sa t a => .sumTo (pre.map f) (sa.map f) (t.map f) a
  | .konst id s => .konst id (s.map f)
  | .squeeze m a => .squeeze m a
  | .unsqueeze m a => .unsqueeze m a
  | .softmax sa t a => .softmax (sa.map f) (t.map f) a
  | .logsoftmax sa t a => .logsoftmax (sa.map f) (t.map f) a
  | .bmatmul bs m k c a b => .bmatmul (bs.map f) (f m) (f k) (f c) a b
  | .btranspose bs m c a => .btranspose (bs.map f) (f m) (f c) a
  | .reshape s s' a => .reshape (s.map f) (s'.map f) a
  | .take bs n tb a => .take (bs.map f) (f n) tb a
  | .put bs n tb a => .put (bs.map f) (f n) tb a
  | .drop bs m n b e post a => .drop (bs.map f) (f m) (f n) (f b) (f e) (post.map f) a
  | .pad bs m n b e post a => .pad (bs.map f) (f m) (f n) (f b) (f e) (post.map f) a
  | .rmax sa t a => .rmax (sa.map f) (t.map f) a
  | .rmaxsel sa t a y => .rmaxsel (sa.map f) (t.map f) a y
  | .abs a => .abs a
  | .erf kid a => .erf kid a
  | .softplus a => .softplus a
  | .scale kid a => .scale kid a
  | .shift kid a => .shift kid a

/-- The state with the dimensions of the emitted instructions renamed. -/
def St.mapDims (f : Nat → Nat) (st : St) : St :=
  { next := st.next, rcode := st.rcode.map (Op.mapDims f), tab := st.tab }

section Naturality
variable (f : Nat → Nat)

theorem mapDims_next (st : St) : (st.mapDims f).next = st.next := rfl

theorem mapDims_adj (st : St) : (st.mapDims f).adj = st.adj := rfl

theorem mapDims_code (st : St) : (st.mapDims f).code = st.code.map (Op.mapDims f) := by
  show (st.rcode.map (Op.mapDims f)).reverse = st.rcode.reverse.map (Op.mapDims f)
  rw [List.map_reverse]

theorem push_mapDims (st : St) (op : Op) : push (st.mapDims f) (op.mapDims f) = (push st op).mapDims f := rfl

theorem setAdj_mapDims (st : St) (a v : Nat) : setAdj (st.mapDims f) a v = (setAdj st a v).mapDims f := rfl

theorem accum_mapDims (st : St) (a c : Nat) : accum (st.mapDims f) a c = (accum st a c).mapDims f := by
  unfold accum
  rw [mapDims_adj]
  cases st.adj a with
  | none => rfl
  | some p => rfl

/-- Emitting an instruction that has no dimensions in it. -/
theorem push_plain (st : St) (op : Op) (h : op.mapDims f = op) : push (st.mapDims f) op = (push st op).mapDims f := by
  rw [← push_mapDims, h]

theorem push_sumTo (st : St) (pre sa t : Shape) (g : Nat) :
    push (st.mapDims f) (.sumTo (pre.map f) (sa.map f) (t.map f) g) = (push st (.sumTo pre sa t g)).mapDims f := rfl
theorem push_sumTo0 (st : St) (sa t : Shape) (g : Nat) :
    push (st.mapDims f) (.sumTo [] (sa.map f) (t.map f) g) = (push st (.sumTo [] sa t g)).mapDims f := rfl
theorem push_expand (st : St) (pre sa t : Shape) (g : Nat) :
    push (st.mapDims f) (.expand (pre.map f) (sa.map f) (t.map f) g) = (push st (.expand pre sa t g)).mapDims f := rfl
theorem push_expand0 (st : St) (sa t : Shape) (g : Nat) :
    push (st.mapDims f) (.expand [] (sa.map f) (t.map f) g) = (push st (.expand [] sa t g)).mapDims f := rfl
theorem push_bmatmul (st : St) (bs : Shape) (m k c a b : Nat) :
    push (st.mapDims f) (.bmatmul (bs.map f) (f m) (f k) (f c) a b) = (push st (.bmatmul bs m k c a b)).mapDims f := rfl
theorem push_btranspose (st : St) (bs : Shape) (m c a : Nat) :
    push (st.mapDims f) (.btranspose (bs.map f) (f m) (f c) a) = (push st (.btranspose bs m c a)).mapDims f := rfl
theorem push_reshape (st : St) (s s' : Shape) (a : Nat) :
    push (st.mapDims f) (.reshape (s.map f) (s'.map f) a) = (push st (.reshape s s' a)).mapDims f := rfl
theorem push_take (st : St) (bs : Shape) (n : Nat) (tb : List (Option Nat)) (a : Nat) :
    push (st.mapDims f) (.take (bs.map f) (f n) tb a) = (push st (.take bs n tb a)).mapDims f := rfl
theorem push_put (st : St) (bs : Shape) (n : Nat) (tb : List (Option Nat)) (a : Nat) :
    push (st.mapDims f) (.put (bs.map f) (f n) tb a) = (push st (.put bs n tb a)).mapDims f := rfl
theorem push_drop (st : St) (bs : Shape) (m n b e : Nat) (post : Shape) (a : Nat) :
    push (st.mapDims f) (.drop (bs.map f) (f m) (f n) (f b) (f e) (post.map f) a)
      = (push st (.drop bs m n b e post a)).mapDims f := rfl
theorem push_pad (st : St) (bs : Shape) (m n b e : Nat) (post : Shape) (a : Nat) :
    push (st.mapDims f) (.pad (bs.map f) (f m) (f n) (f b) (f e) (post.map f) a)
      = (push st (.pad bs m n b e post a)).mapDims f := rfl
theorem push_rmaxsel (st : St) (sa t : Shape) (a y : Nat) :
    push (st.mapDims f) (.rmaxsel (sa.map f) (t.map f) a y) = (push st (.rmaxsel sa t a y)).mapDims f := rfl
theorem push_matmul (st : St) (k a b : Nat) :
    push (st.mapDims f) (.matmul (f k) a b) = (push st (.matmul k a b)).mapDims f := rfl

theorem vjp_mapDims (shp : Nat → Shape) (k : Nat) (st : St) (g : Nat) (op : Op) :
    vjp (fun j => (shp j).map f) k (st.mapDims f) g (op.mapDims f) = (vjp shp k st g op).mapDims f := by
  cases op with
  | matmul kk a b =>
    simp only [Op.mapDims, vjp]
    match h : shp k with
    | [] => rfl
    | [_] => rfl
    | [m, c] =>
      simp only [List.map, mapDims_next, accum_mapDims, push_matmul, push_plain f _ (.transpose _) rfl, Op.mapDims]
    | _ :: _ :: _ :: _ => rfl
  | _ =>
    simp only [Op.mapDims, vjp, mapDims_next, accum_mapDims, push_sumTo, push_sumTo0, push_expand, push_expand0,
      push_bmatmul, push_btranspose, push_reshape, push_take, push_put, push_drop, push_pad,
      push_rmaxsel,
      push_plain f _ (.add _ _) rfl, push_plain f _ (.sub _ _) rfl, push_plain f _ (.mul _ _) rfl, push_plain
      f _ (.neg _) rfl, push_plain f _ (.ident _) rfl, push_plain f _ (.exp _) rfl, push_plain f _ (.tanh _)
      rfl, push_plain f _ (.sigmoid _) rfl, push_plain f _ (.relu _) rfl, push_plain f _ (.sign _) rfl,
      push_plain f _ (.transpose _) rfl, push_plain f _ (.div _ _) rfl, push_plain f _ (.recip _) rfl,
      push_plain f _ (.sqrt _) rfl, push_plain f _ (.log _) rfl, push_plain f _ (.squeeze _ _) rfl, push_plain
      f _ (.unsqueeze _ _) rfl, push_plain f _ (.abs _) rfl, push_plain f _ (.erf _ _) rfl, push_plain f _
      (.softplus _) rfl, push_plain f _ (.scale _ _) rfl, push_plain f _ (.shift _ _) rfl]

theorem stepBack_mapDims (shp : Nat → Shape) (n : Nat) (op : Op) (st : St) :
    stepBack (fun j => (shp j).map f) n (op.mapDims f) (st.mapDims f) = (stepBack shp n op st).mapDims f := by
  unfold stepBack
  rw [mapDims_adj]
  cases st.adj n with
  | none => rfl
  | some g => exact vjp_mapDims f shp n st g op

theorem bwd_mapDims (shp : Nat → Shape) (ops : List Op) (n : Nat) (st : St) :
    bwd (fun j => (shp j).map f) (ops.map (Op.mapDims f)) n (st.mapDims f) = (bwd shp ops n st).mapDims f := by
  induction ops generalizing n with
  | nil => rfl
  | cons op ops ih =>
    show stepBack _ n (op.mapDims f) (bwd _ (ops.map (Op.mapDims f)) (n + 1) (st.mapDims f)) = _
    rw [ih, stepBack_mapDims]
    rfl

/-- Differentiating commutes with renaming the dimensions. -/
theorem backward_mapDims (shp : Nat → Shape) (nin : Nat) (ops : List Op) (out : Nat) :
    backward (fun j => (shp j).map f) nin (ops.map (Op.mapDims f)) out = (backward shp nin ops out).mapDims f := by
  unfold backward
  rw [List.length_map]
  exact bwd_mapDims f shp ops nin (initSt (nin + ops.length) out)

end Naturality

/-! ### The shape check of a coded program -/

/-- A monomial: a coefficient and the sizes it is multiplied by (their numbers, in any order). -/
abbrev Mono := Nat × List Nat

def prodv : List Nat → Nat
  | [] => 1
  | x :: xs => x * prodv xs

/-- The value of a monomial when size `x` is `ρ x`. -/
def Mono.eval (ρ : Nat → Nat) (m : Mono) : Nat := m.1 * prodv (m.2.map ρ)

def Mono.mul (a b : Mono) : Mono := (a.1 * b.1, a.2 ++ b.2)

def insSorted (x : Nat) : List Nat → List Nat
  | [] => [x]
  | y :: ys => if x ≤ y then x :: y :: ys else y :: insSorted x ys

def isort : List Nat → List Nat
  | [] => []
  | x :: xs => insSorted x (isort xs)

/-- A monomial with its sizes in order: two monomials with the same normal form have the same value. -/
def Mono.norm (m : Mono) : Mono := (m.1, isort m.2)

theorem prodv_append (xs ys : List Nat) : prodv (xs ++ ys) = prodv xs * prodv ys := by
  induction xs with
  | nil => show prodv ys = 1 * prodv ys; rw [Nat.one_mul]
  | cons x xs ih => show x * prodv (xs ++ ys) = x * prodv xs * prodv ys; rw [ih, Nat.mul_assoc]

theorem prodv_insSorted (ρ : Nat → Nat) (x : Nat) (ys : List Nat) :
    prodv ((insSorted x ys).map ρ) = ρ x * prodv (ys.map ρ) := by
  induction ys with
  | nil => rfl
  | cons y ys ih =>
    unfold insSorted
    by_cases h : x ≤ y
    · rw [ite_eq_left h]; rfl
    · rw [ite_eq_right h]
      show ρ y * prodv ((insSorted x ys).map ρ) = ρ x * (ρ y * prodv (ys.map ρ))
      rw [ih, Nat.mul_left_comm]

theorem prodv_isort (ρ : Nat → Nat) (xs : List Nat) : prodv ((isort xs).map ρ) = prodv (xs.map ρ) := by
  induction xs with
  | nil => rfl
  | cons x xs ih =>
    show prodv ((insSorted x (isort xs)).map ρ) = ρ x * prodv (xs.map ρ)
    rw [prodv_insSorted, ih]

theorem Mono.eval_norm (ρ : Nat → Nat) (m : Mono) : m.norm.eval ρ = m.eval ρ := by
  show m.1 * prodv ((isort m.2).map ρ) = m.1 * prodv (m.2.map ρ)
  rw [prodv_isort]

theorem Mono.eval_mul (ρ : Nat → Nat) (a b : Mono) : (a.mul b).eval ρ = a.eval ρ * b.eval ρ := by
  show a.1 * b.1 * prodv ((a.2 ++ b.2).map ρ) = a.1 * prodv (a.2.map ρ) * (b.1 * prodv (b.2.map ρ))
  rw [List.map_append, prodv_append, Nat.mul_mul_mul_comm]

/-- What a code stands for: itself below `B`, the monomial the table gives from `B` up. -/
def codeMono (B : Nat) (mono : Nat → Mono) (n : Nat) : Mono := if n < B then (n, []) else mono n

/-- The number a code is in the run where size `x` is `ρ x`. -/
def codeVal (B : Nat) (mono : Nat → Mono) (ρ : Nat → Nat) (n : Nat) : Nat := (codeMono B mono n).eval ρ

theorem codeVal_lit {B : Nat} (mono : Nat → Mono) (ρ : Nat → Nat) {n : Nat} (h : n < B) :
    codeVal B mono ρ n = n := by
  unfold codeVal codeMono
  rw [ite_eq_left h]
  show n * 1 = n
  exact Nat.mul_one n

/-- The number of entries of a coded shape, as a monomial. -/
def shapeMono (B : Nat) (mono : Nat → Mono) : Shape → Mono
  | [] => (1, [])
  | d :: ds => (codeMono B mono d).mul (shapeMono B mono ds)

theorem shapeMono_eval (B : Nat) (mono : Nat → Mono) (ρ : Nat → Nat) (s : Shape) :
    (shapeMono B mono s).eval ρ = prod (s.map (codeVal B mono ρ)) := by
  induction s with
  | nil => rfl
  | cons d ds ih =>
    show ((codeMono B mono d).mul (shapeMono B mono ds)).eval ρ = codeVal B mono ρ d * prod (ds.map (codeVal B mono ρ))
    rw [Mono.eval_mul, ih]
    rfl

/--
What a size is besides itself: `(x0, p, q)` says it is size `x0` plus `p` less `q`. `L - 1`, the size that is left
of an axis of size `L` without its last place, is `(L, 0, 1)`; a size of its own is `(itself, 0, 0)`.
-/
abbrev Shift := Nat × Nat × Nat

/-- Whether the sizes of a run are the ones the shifts say (which asks of `L` that it is at least 1). -/
def ShiftsHold (sh : Nat → Shift) (ρ : Nat → Nat) : Prop := ∀ x, ρ x + (sh x).2.2 = ρ (sh x).1 + (sh x).2.1

/-- Whether code `m` is code `n` plus the number `d`. -/
def moreBy (B : Nat) (mono : Nat → Mono) (sh : Nat → Shift) (m n d : Nat) : Bool :=
  if m < B ∧ n < B then decide (m = n + d)
  else
    match codeMono B mono m, codeMono B mono n with
    | (1, [x]), (1, [y]) =>
      decide ((sh x).1 = (sh y).1) && decide ((sh x).2.1 + (sh y).2.2 = (sh y).2.1 + (sh x).2.2 + d)
    | _, _ => false

theorem moreBy_sound {B : Nat} {mono : Nat → Mono} {sh : Nat → Shift} {ρ : Nat → Nat} (hρ : ShiftsHold sh ρ)
    {m n d : Nat} (h : moreBy B mono sh m n d = true) : codeVal B mono ρ m = codeVal B mono ρ n + d := by
  unfold moreBy at h
  by_cases hl : m < B ∧ n < B
  · rw [ite_eq_left hl] at h
    rw [codeVal_lit mono ρ hl.1, codeVal_lit mono ρ hl.2]
    exact of_decide_eq_true h
  · rw [ite_eq_right hl] at h
    split at h
    · rename_i x y hm hn
      simp only [Bool.and_eq_true, decide_eq_true_eq] at h
      have ex : codeVal B mono ρ m = ρ x := by
        unfold codeVal; rw [hm]; show 1 * (ρ x * 1) = ρ x; omega
      have ey : codeVal B mono ρ n = ρ y := by
        unfold codeVal; rw [hn]; show 1 * (ρ y * 1) = ρ y; omega
      have hx := hρ x
      have hy := hρ y
      rw [h.1] at hx
      rw [ex, ey]
      omega
    · cases h

/-- Whether code `m` is the sum of codes `b`, `n` and `e`, at most one of which is not a number. -/
def addsUp (B : Nat) (mono : Nat → Mono) (sh : Nat → Shift) (m b n e : Nat) : Bool :=
  if b < B ∧ e < B then moreBy B mono sh m n (b + e)
  else if b < B ∧ n < B then moreBy B mono sh m e (b + n)
  else if n < B ∧ e < B then moreBy B mono sh m b (n + e)
  else false

theorem addsUp_sound {B : Nat} {mono : Nat → Mono} {sh : Nat → Shift} {ρ : Nat → Nat} (hρ : ShiftsHold sh ρ)
    {m b n e : Nat} (h : addsUp B mono sh m b n e = true) :
    codeVal B mono ρ m = codeVal B mono ρ b + codeVal B mono ρ n + codeVal B mono ρ e := by
  unfold addsUp at h
  by_cases h1 : b < B ∧ e < B
  · rw [ite_eq_left h1] at h
    rw [moreBy_sound hρ h, codeVal_lit mono ρ h1.1, codeVal_lit mono ρ h1.2]
    omega
  · rw [ite_eq_right h1] at h
    by_cases h2 : b < B ∧ n < B
    · rw [ite_eq_left h2] at h
      rw [moreBy_sound hρ h, codeVal_lit mono ρ h2.1, codeVal_lit mono ρ h2.2]
      omega
    · rw [ite_eq_right h2] at h
      by_cases h3 : n < B ∧ e < B
      · rw [ite_eq_left h3] at h
        rw [moreBy_sound hρ h, codeVal_lit mono ρ h3.1, codeVal_lit mono ρ h3.2]
        omega
      · rw [ite_eq_right h3] at h
        cases h

/--
The shape check of one instruction of a coded program. Everything `opOk` asks that is an equality of shapes is asked
of the codes; the arithmetic is asked of the monomials, or, for the ends left out or padded, of the shifts; and an
index table needs numbers.
-/
def opOkS (B : Nat) (mono : Nat → Mono) (sh : Nat → Shift) (shp : Nat → Shape) (n : Nat) : Op → Bool
  | .reshape s t a =>
    decide (a < n) && decide (shp a = s) && decide (shp n = t) &&
      decide ((shapeMono B mono s).norm = (shapeMono B mono t).norm)
  | .take bs k tb a => opOk shp n (.take bs k tb a) && decide (k < B) && decide (tb.length < B)
  | .put bs k tb a => opOk shp n (.put bs k tb a) && decide (k < B) && decide (tb.length < B)
  | .drop bs m k b e post a =>
    decide (a < n) && decide (shp a = bs ++ m :: post) && decide (shp n = bs ++ k :: post) &&
      addsUp B mono sh m b k e
  | .pad bs m k b e post a =>
    decide (a < n) && decide (shp a = bs ++ k :: post) && decide (shp n = bs ++ m :: post) &&
      addsUp B mono sh m b k e
  | op => opOk shp n op

def wfProgS (B : Nat) (mono : Nat → Mono) (sh : Nat → Shift) (shp : Nat → Shape) : List Op → Nat → Bool
  | [], _ => true
  | op :: ops, n => opOkS B mono sh shp n op && wfProgS B mono sh shp ops (n + 1)

section Sound
variable {f : Nat → Nat}

theorem bokA_map (h1 : f 1 = 1) {sa t : Shape} (h : bokA sa t = true) : bokA (sa.map f) (t.map f) = true := by
  induction sa generalizing t with
  | nil =>
    cases t with
    | nil => rfl
    | cons e es => simp [bokA] at h
  | cons d ds ih =>
    cases t with
    | nil => simp [bokA] at h
    | cons e es =>
      simp only [bokA, Bool.and_eq_true, Bool.or_eq_true, decide_eq_true_eq] at h
      simp only [List.map, bokA, Bool.and_eq_true, Bool.or_eq_true, decide_eq_true_eq]
      refine ⟨?_, ih h.2⟩
      cases h.1 with
      | inl e1 => exact Or.inl (congrArg f e1)
      | inr e1 => exact Or.inr (by rw [e1, h1])

theorem sqShape_map (h1 : f 1 = 1) {m : List Bool} {s t : Shape} (h : sqShape m s = some t) :
    sqShape m (s.map f) = some (t.map f) := by
  induction m generalizing s t with
  | nil =>
    cases s with
    | nil => simp only [sqShape, Option.some.injEq] at h; rw [← h]; rfl
    | cons d ds => simp [sqShape] at h
  | cons b m ih =>
    cases s with
    | nil => cases b <;> simp [sqShape] at h
    | cons d ds =>
      cases b with
      | true =>
        simp only [sqShape] at h
        by_cases hd : d = 1
        · rw [ite_eq_left hd] at h
          show (if f d = 1 then sqShape m (ds.map f) else none) = _
          rw [hd, h1, ite_eq_left rfl]
          exact ih h
        · rw [ite_eq_right hd] at h; cases h
      | false =>
        simp only [sqShape] at h
        cases hr : sqShape m ds with
        | none => rw [hr] at h; cases h
        | some r =>
          rw [hr] at h
          simp only [Option.some.injEq] at h
          show (match sqShape m (ds.map f) with | some r => some (f d :: r) | none => none) = _
          rw [ih hr, ← h]
          rfl

end Sound

section Main
variable (B : Nat) (mono : Nat → Mono) (sh : Nat → Shift) (ρ : Nat → Nat)

theorem opOkS_sound (hB : 1 < B) (hρ : ShiftsHold sh ρ) (shp : Nat → Shape) (n : Nat) (op : Op)
    (h : opOkS B mono sh shp n op = true) :
    opOk (fun j => (shp j).map (codeVal B mono ρ)) n (op.mapDims (codeVal B mono ρ)) = true := by
  have h1 : codeVal B mono ρ 1 = 1 := codeVal_lit mono ρ hB
  cases op with
  | squeeze m a =>
    simp only [opOkS, opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.mapDims, opOk, Bool.and_eq_true, decide_eq_true_eq]
    exact ⟨h.1, sqShape_map h1 h.2⟩
  | unsqueeze m a =>
    simp only [opOkS, opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.mapDims, opOk, Bool.and_eq_true, decide_eq_true_eq]
    exact ⟨h.1, sqShape_map h1 h.2⟩
  | reshape s t a =>
    simp only [opOkS, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.mapDims, opOk, Bool.and_eq_true, decide_eq_true_eq]
    refine ⟨⟨⟨h.1.1.1, congrArg _ h.1.1.2⟩, congrArg _ h.1.2⟩, ?_⟩
    rw [← shapeMono_eval, ← shapeMono_eval, ← Mono.eval_norm, h.2, Mono.eval_norm]
  | take bs k tb a =>
    simp only [opOkS, opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.mapDims, opOk, Bool.and_eq_true, decide_eq_true_eq]
    obtain ⟨⟨⟨⟨⟨ha, e1⟩, e2⟩, ht⟩, hk⟩, hl⟩ := h
    refine ⟨⟨⟨ha, ?_⟩, ?_⟩, ?_⟩
    · rw [e1, List.map_append]; rfl
    · rw [e2, List.map_append]
      show _ ++ [codeVal B mono ρ tb.length] = _
      rw [codeVal_lit mono ρ hl]
    · rw [codeVal_lit mono ρ hk]; exact ht
  | put bs k tb a =>
    simp only [opOkS, opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.mapDims, opOk, Bool.and_eq_true, decide_eq_true_eq]
    obtain ⟨⟨⟨⟨⟨ha, e1⟩, e2⟩, ht⟩, hk⟩, hl⟩ := h
    refine ⟨⟨⟨ha, ?_⟩, ?_⟩, ?_⟩
    · rw [e1, List.map_append]
      show _ ++ [codeVal B mono ρ tb.length] = _
      rw [codeVal_lit mono ρ hl]
    · rw [e2, List.map_append]; rfl
    · rw [codeVal_lit mono ρ hk]; exact ht
  | drop bs m k b e post a | pad bs m k b e post a =>
    simp only [opOkS, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.mapDims, opOk, Bool.and_eq_true, decide_eq_true_eq]
    refine ⟨⟨⟨h.1.1.1, ?_⟩, ?_⟩, ?_⟩
    · rw [h.1.1.2, List.map_append]; rfl
    · rw [h.1.2, List.map_append]; rfl
    · exact addsUp_sound hρ h.2
  | matmul k a b =>
    simp only [opOkS, opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.mapDims, opOk, Bool.and_eq_true, decide_eq_true_eq]
    generalize hs : shp n = sn at h
    match sn, h with
    | [m, c], h =>
      simp only [Bool.and_eq_true, decide_eq_true_eq] at h
      simp only [List.map, Bool.and_eq_true, decide_eq_true_eq]
      exact ⟨h.1, by rw [h.2.1]; rfl, by rw [h.2.2]; rfl⟩
    | [], h => simp at h
    | [_], h => simp at h
    | _ :: _ :: _ :: _, h => simp at h
  | transpose a =>
    simp only [opOkS, opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.mapDims, opOk, Bool.and_eq_true, decide_eq_true_eq]
    generalize hs : shp n = sn at h
    match sn, h with
    | [c, m], h =>
      simp only [decide_eq_true_eq] at h
      simp only [List.map, decide_eq_true_eq]
      exact ⟨h.1, by rw [h.2]; rfl⟩
    | [], h => simp at h
    | [_], h => simp at h
    | _ :: _ :: _ :: _, h => simp at h
  | _ =>
    simp only [opOkS, opOk, Bool.and_eq_true, decide_eq_true_eq] at h
    simp only [Op.mapDims, opOk, Bool.and_eq_true, decide_eq_true_eq]
    simp_all [List.map_append, bokA_map h1]

theorem wfProgS_sound (hB : 1 < B) (hρ : ShiftsHold sh ρ) (shp : Nat → Shape) (ops : List Op) (n : Nat)
    (h : wfProgS B mono sh shp ops n = true) :
    wfProg (fun j => (shp j).map (codeVal B mono ρ)) (ops.map (Op.mapDims (codeVal B mono ρ))) n = true := by
  induction ops generalizing n with
  | nil => rfl
  | cons op ops ih =>
    simp only [wfProgS, Bool.and_eq_true] at h
    simp only [List.map, wfProg, Bool.and_eq_true]
    exact ⟨opOkS_sound B mono sh ρ hB hρ shp n op h.1, ih (n + 1) h.2⟩

/--
The gradient of a symbolic program is right in every run. `shp` and `ops` are the coded program, checked by
`wfProgS`; `ρ` gives each size its number in some run (one in which `L - 1` is one less than `L`: `ShiftsHold`), and `val` turns a code into its number there. The program of
that run is `ops` with its dimensions substituted, and the gradient program of that run, as `backward` builds it for
the run's own shapes, is the one built once for the codes, substituted the same way (the first conjunct). The second
conjunct is `backward_correct` for the run.
-/
theorem backward_correct_sym {R : Type} [CRing R] (F : Fns R) (hB : 1 < B) (hρ : ShiftsHold sh ρ) (shp : Nat → Shape) (nin : Nat)
    (ops : List Op) (out : Nat) (hwf : wfProgS B mono sh shp ops nin = true) (hout : out < nin + ops.length)
    (env denv : Nat → T R) (seed : T R) :
    let val := codeVal B mono ρ
    let shp' := fun j => (shp j).map val
    let ops' := ops.map (Op.mapDims val)
    backward shp' nin ops' out = (backward shp nin ops out).mapDims val ∧
    sum nin (fun j => dot (shp' j) (grad F shp' nin ops' out env seed j) (denv j))
      = dot (shp' out) seed (runT F ops' nin env denv out) := by
  intro val shp' ops'
  refine ⟨backward_mapDims val shp nin ops out, ?_⟩
  have hlen : out < nin + ops'.length := by
    show out < nin + (ops.map (Op.mapDims val)).length
    rw [List.length_map]; exact hout
  exact backward_correct F shp' nin ops' out (wfProgS_sound B mono sh ρ hB hρ shp ops nin hwf) hlen env denv seed

end Main

end Nfcxx.Autograd
