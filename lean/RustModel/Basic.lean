import RustModel.Attr
import Lean.Elab.Tactic.Basic
import Lean.Meta.Match.MatcherApp.Basic

/-!
What the definitions written by `scripts/pathb-to-lean.rb` are made of (docs/notes/pathb-lean.md): the result of a
Rust function, the operations that can fail, the standard-library calls the translator knows with the specification
of each, and the `progress` tactic that steps through a translated body one specification at a time.
-/

namespace Rust

/-- Why a Rust function panicked. -/
inductive Panic where
  | explicit     -- `panic!`, a failed `assert!`, and the other panic functions of `core`
  | divByZero    -- `/` or `%` by zero
  | divOverflow  -- `MIN / -1` or `MIN % -1`
  | overflow     -- a signed operation of C++ whose result does not fit
  | undefined    -- other undefined behaviour of C++: a shift out of range, `__builtin_unreachable`, no `return`
  deriving Repr, DecidableEq

/-- A value, a panic, or (the `none` of `Option`) a run that does not end. -/
abbrev Result (α : Type) := ExceptT Panic Option α

def ok {α : Type} (v : α) : Result α := ExceptT.mk (some (.ok v))
def fail {α : Type} (e : Panic) : Result α := ExceptT.mk (some (.error e))

/-- What a result is, to compare and to print. -/
def outcome {α : Type} (m : Result α) : Option (Except Panic α) := m.run

instance {α : Type} [Repr α] : Repr (Result α) where
  reprPrec m p :=
    match m.run with
    | some (.ok v) => reprPrec v p
    | some (.error e) => "panic: " ++ reprPrec e p
    | none => "diverges"

/-- `m` returns (no panic, no divergence), and what it returns satisfies `P`. -/
def Holds {α : Type} (m : Result α) (P : α → Prop) : Prop := ∃ v, m = ok v ∧ P v

@[simp] theorem pure_eq_ok {α : Type} (v : α) : (pure v : Result α) = ok v := rfl
@[simp] theorem ok_bind {α β : Type} (v : α) (f : α → Result β) : (ok v >>= f) = f v := rfl
@[simp] theorem fail_bind {α β : Type} (e : Panic) (f : α → Result β) : (fail e >>= f) = fail e := rfl

theorem Holds.ok {α : Type} {v : α} {P : α → Prop} (h : P v) : Holds (Rust.ok v) P := ⟨v, rfl, h⟩
theorem Holds.pure {α : Type} {v : α} {P : α → Prop} (h : P v) : Holds (Pure.pure v : Result α) P := ⟨v, rfl, h⟩

theorem Holds.bind {α β : Type} {m : Result α} {f : α → Result β} {P : α → Prop} {Q : β → Prop}
    (hm : Holds m P) (hf : ∀ v, P v → Holds (f v) Q) : Holds (m >>= f) Q := by
  obtain ⟨v, rfl, hv⟩ := hm
  exact hf v hv

theorem Holds.mono {α : Type} {m : Result α} {P Q : α → Prop} (h : Holds m P) (hpq : ∀ v, P v → Q v) : Holds m Q := by
  obtain ⟨v, e, hv⟩ := h
  exact ⟨v, e, hpq v hv⟩

theorem Holds.eq {α : Type} {m : Result α} {v : α} (h : Holds m (· = v)) : m = Rust.ok v := by
  obtain ⟨w, e, rfl⟩ := h
  exact e

/-! ## Operations that can fail -/

/-- The index `i` into an array of `n` elements; out of bounds is the failure `e` (a panic in Rust, undefined
behaviour in C++). -/
def index (e : Panic) (n : Nat) (i : Int) : Result (Fin n) :=
  if h : 0 ≤ i ∧ i.toNat < n then ok ⟨i.toNat, h.2⟩ else fail e

@[rust_spec] theorem index_spec {e : Panic} {n : Nat} {i : Int} (h0 : 0 ≤ i) (h1 : i.toNat < n) :
    Holds (index e n i) (fun k => k.val = i.toNat) := by
  simp only [index, dif_pos (And.intro h0 h1)]
  exact ⟨_, rfl, rfl⟩

/-- The index `i` into a slice of `n` elements; out of bounds is a panic. -/
def sliceIndex (n : Nat) (i : Int) : Result Nat :=
  if 0 ≤ i ∧ i.toNat < n then ok i.toNat else fail .explicit

@[rust_spec] theorem sliceIndex_spec {n : Nat} {i : Int} (h0 : 0 ≤ i) (h1 : i.toNat < n) :
    Holds (sliceIndex n i) (fun k => k = i.toNat) := by
  simp only [sliceIndex, if_pos (And.intro h0 h1)]
  exact ⟨_, rfl, rfl⟩

/-- A slice reference names `len` elements of an object that has `n`: any other length is not a program this says
anything about. -/
def sameLen (n len : Nat) : Result Unit :=
  if n = len then ok () else fail .undefined

@[rust_spec] theorem sameLen_spec {n len : Nat} (h : n = len) : Holds (sameLen n len) (fun _ => True) := by
  simp only [sameLen, if_pos h]
  exact ⟨_, rfl, trivial⟩

/-- A slice handed back to the array it was made from. -/
def toVector {α : Type} (n : Nat) (a : Array α) : Result (Vector α n) :=
  if h : a.size = n then ok ⟨a, h⟩ else fail .undefined

@[rust_spec] theorem toVector_spec {α : Type} {n : Nat} {a : Array α} (h : a.size = n) :
    Holds (toVector n a) (fun v => v.toArray = a) := by
  simp only [toVector, dif_pos h]
  exact ⟨_, rfl, rfl⟩

/-- `/` on unsigned integers. -/
def udiv {α : Type} [Div α] [OfNat α 0] [DecidableEq α] (x y : α) : Result α :=
  if y = 0 then fail .divByZero else ok (x / y)

/-- `%` on unsigned integers. -/
def urem {α : Type} [Mod α] [OfNat α 0] [DecidableEq α] (x y : α) : Result α :=
  if y = 0 then fail .divByZero else ok (x % y)

/-- `/` on signed integers: `min` is the type's least value. -/
def sdiv {α : Type} [Div α] [Neg α] [OfNat α 0] [OfNat α 1] [DecidableEq α] (min x y : α) : Result α :=
  if y = 0 then fail .divByZero else if x = min ∧ y = -1 then fail .divOverflow else ok (x / y)

/-- `%` on signed integers. -/
def srem {α : Type} [Mod α] [Neg α] [OfNat α 0] [OfNat α 1] [DecidableEq α] (min x y : α) : Result α :=
  if y = 0 then fail .divByZero else if x = min ∧ y = -1 then fail .divOverflow else ok (x % y)

@[rust_spec] theorem udiv_spec {α : Type} [Div α] [OfNat α 0] [DecidableEq α] {x y : α} (h : y ≠ 0) :
    Holds (udiv x y) (· = x / y) := by simp [udiv, h, Holds]

@[rust_spec] theorem urem_spec {α : Type} [Mod α] [OfNat α 0] [DecidableEq α] {x y : α} (h : y ≠ 0) :
    Holds (urem x y) (· = x % y) := by simp [urem, h, Holds]

@[rust_spec] theorem sdiv_spec {α : Type} [Div α] [Neg α] [OfNat α 0] [OfNat α 1] [DecidableEq α] {min x y : α}
    (h : y ≠ 0) (ho : ¬(x = min ∧ y = -1)) : Holds (sdiv min x y) (· = x / y) := by simp [sdiv, h, ho, Holds]

@[rust_spec] theorem srem_spec {α : Type} [Mod α] [Neg α] [OfNat α 0] [OfNat α 1] [DecidableEq α] {min x y : α}
    (h : y ≠ 0) (ho : ¬(x = min ∧ y = -1)) : Holds (srem min x y) (· = x % y) := by simp [srem, h, ho, Holds]

/-! ## The standard library's calls -/

/-- `x.saturating_add(y)` on an unsigned type: the sum, or the type's largest value when it does not fit. -/
def satAdd {α : Type} [Add α] [LT α] [DecidableRel (α := α) (· < ·)] (top x y : α) : α :=
  if x + y < x then top else x + y

/-- `x.saturating_sub(y)` on an unsigned type: the difference, or zero when `y` is larger. -/
def satSub {α : Type} [Sub α] [OfNat α 0] [LT α] [DecidableRel (α := α) (· < ·)] (x y : α) : α :=
  if x < y then 0 else x - y

/-! ## `progress` -/

open Lean Elab Tactic Meta in
/-- One step through a goal `Rust.Holds body Q`, after reducing the `let`s and the `match`es on a constructor at its
head: an `if` or a `match` is split, a final value leaves `Q` of it, and for a call a local hypothesis or a
`@[rust_spec]` theorem is applied. After a call the continuation gets the value `v` and what the specification says of
it, `hv`; when that is an equation, `v` is replaced. What the specification needs and neither a hypothesis nor `decide`
gives is left as goals, after the continuation. -/
elab "progress" : tactic => do
  evalTactic (← `(tactic| try dsimp (config := { zetaHave := true }) only))
  withMainContext do
    let goal ← instantiateMVars (← (← getMainGoal).getType)
    unless goal.isAppOf ``Rust.Holds do throwError "progress: the goal is not a `Rust.Holds`"
    let body := goal.getArg! 1
    if body.isAppOf ``ite || body.isAppOf ``dite || (← matchMatcherApp? body).isSome then
      evalTactic (← `(tactic| split))
      return
    if body.isAppOf ``Pure.pure || body.isAppOf ``Rust.ok then
      evalTactic (← `(tactic| first | apply Rust.Holds.pure | apply Rust.Holds.ok))
      return
    let isBind := body.isAppOf ``Bind.bind
    let mut specs : Array Term := #[]
    for d in (← getLCtx) do
      unless d.isImplementationDetail do
        if ← forallTelescopeReducing d.type fun _ t => pure (t.isAppOf ``Rust.Holds) then
          specs := specs.push (mkIdent d.userName)
    for n in (← labelled `rust_spec) do
      specs := specs.push (mkIdent n)
    for s in specs do
      let saved ← saveState
      try
        if isBind then
          evalTactic (← `(tactic| apply Rust.Holds.bind))
        else
          evalTactic (← `(tactic| apply Rust.Holds.mono))
        let goals ← getGoals
        let tagged (names : List Name) (g : MVarId) : TacticM Bool :=
          return names.any ((← g.getTag).eraseMacroScopes.componentsRev.head? == some ·)
        let some call ← goals.findM? (tagged [`hm, `h]) | throwError "progress: no call goal"
        let some rest ← goals.findM? (tagged [`hf, `hpq]) | throwError "progress: no rest goal"
        let others := goals.filter fun g => g != call && g != rest
        setGoals [call]
        evalTactic (← `(tactic| apply $s))
        evalTactic (← `(tactic| all_goals first | assumption | decide | skip))
        let needed ← getGoals
        setGoals [rest]
        let v := mkIdent `v
        let hv := mkIdent `hv
        evalTactic (← `(tactic| intro $v:ident $hv:ident))
        evalTactic (← `(tactic| try subst $v:ident))
        setGoals ((← getGoals) ++ needed ++ (← others.filterM fun g => return !(← g.isAssigned)))
        return
      catch _ => saved.restore
    throwError "progress: no specification applies to{indentExpr body}"

end Rust
