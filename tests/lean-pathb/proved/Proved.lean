/-
Definitions of the fragment (numbers, Booleans, structures, `Option`, `List`), and for each one a theorem about the
dump the Lean front end writes for it (docs/notes/lean-pathb.md, "A proved lowering"; run.sh checks the rest of the chain).

`pathb_proved_prog Fx.entry as Fx.prog` exports `Fx.entry` as scripts/lean-pathb-run.sh does and defines `Fx.prog`:
the functions of that dump that the proved lowering wrote, as data. The dump holds the text of
`PathBProved.compileProg Fx.prog` for them, so `*_emitted` below says what the dump computes, under the meaning of
the dump given in lean/PathBProved/IR.lean: the Lean definition, on every argument.

The dump the theorems are about is the one this file's own export makes. run.sh checks that the dump
scripts/lean-pathb-run.sh makes from the definitions is the same text. That is a check and not a given: what Lean's
compiler gives for a definition depends on what it has compiled before in the same process (a second export of
`Fx.entry` in this file inlines `Fx.band`), so nothing after the definitions may come before the export.

The numbers 0 to 15 are the indices of the functions in the dump (`Fx.entry` is the entry, 0); an `example` below
holds the table.
-/
import LeanPathB
open PathBProved

namespace Fx

def clampAdd (a b : Nat) : Nat := if a + b < 1000 then a + b else 1000
def isSmall (a : Nat) : Bool := a < 1000
def poly (a b : Nat) : Nat := a * b + (a - b) * 3
def eqn (a b : Nat) : Bool := a == b
def pick (c : Bool) (a b : Nat) : Nat := if c then a else b
def band (x y : Bool) : Bool := match x with | true => y | false => false
def fact : Nat → Nat
  | 0 => 1
  | n + 1 => (n + 1) * fact n
def sumTo (n acc : Nat) : Nat := match n with
  | 0 => acc
  | k + 1 => sumTo k (acc + k + 1)
structure Pt where
  x : Nat
  y : Nat

def mkPt (a b : Nat) : Pt := ⟨a, b⟩
def swap (p : Pt) : Pt := ⟨p.y, p.x⟩
def norm1 (p : Pt) : Nat := p.x + p.y
def getOr (o : Option Nat) (d : Nat) : Nat := match o with
  | some v => v
  | none => d
def firstBig (a b : Nat) : Option Nat := if a < 1000 then (if b < 1000 then none else some b) else some a
def sumList : List Nat → Nat
  | [] => 0
  | x :: xs => x + sumList xs
def upTo : Nat → List Nat
  | 0 => []
  | n + 1 => n :: upTo n

/-- Not in the fragment (`≤` is a runtime helper in the dump): the exporter writes it as before. -/
def atMost (a b : Nat) : Bool := a ≤ b

def entry : Nat :=
  clampAdd (poly 7 5) (fact 5) + pick (band (isSmall 3) (eqn 4 4)) (sumTo 10 0) 1 +
    norm1 (swap (mkPt 3 4)) + getOr (firstBig 5 2000) 9 + sumList (upTo 6)

/-- An entry whose callee is outside the fragment (run.sh). -/
def mixed : Nat := if atMost 3 4 then fact 4 else 0

end Fx

-- end of the definitions (run.sh gives scripts/lean-pathb-run.sh the file up to this line)

pathb_proved_prog Fx.entry as Fx.prog

namespace Fx
open PathBProved.Src

/-- Every function of `prog` is lowered by the proved function. -/
theorem prog_lowered : prog.all (fun p => (compileFun p.2).isSome) = true := by decide

/-- The indices used below. When the export orders the functions differently, this fails first. -/
example : prog.map (fun p => (p.1, p.2.name)) =
    [(0, "Fx.entry"), (1, "Fx.sumList"), (2, "Fx.upTo"), (3, "Fx.getOr"), (4, "Fx.firstBig"), (5, "Fx.norm1"),
     (6, "Fx.swap"), (7, "Fx.mkPt"), (8, "Fx.pick"), (9, "Fx.sumTo"), (10, "Fx.band"), (11, "Fx.eqn"),
     (12, "Fx.isSmall"), (13, "Fx.clampAdd"), (14, "Fx.fact"), (15, "Fx.poly")] := by decide

/-! How the Lean values are values of the dump: a `Nat` is itself, a `Bool` is 0 or 1, a structure is constructor 0
with its fields, `none` and `[]` are 0 (constructors without fields are their index), `some v` and `x :: xs` are
constructor 1. These are definitions: that the runtime lays values out so is part of what is trusted. -/

def encPt (p : Pt) : Val := .ctor 0 [.nat p.x, .nat p.y]
def encOpt : Option Nat → Val
  | none => .nat 0
  | some v => .ctor 1 [.nat v]
def encList : List Nat → Val
  | [] => .nat 0
  | x :: xs => .ctor 1 [.nat x, encList xs]

/-! The source side: `prog`, which is LCNF as data, evaluates to the Lean definitions. This is what makes
the reading of LCNF (`LeanPathB.Proved.reifyDecl`) and Lean's own compilation to LCNF checked, not trusted, for
these functions. -/

section
variable (ext : Nat → List (Option Val) → Option Val)

local macro "eval_src" " [" ls:Lean.Parser.Tactic.simpLemma,* "]" : tactic =>
  `(tactic| simp [prog, Prog.ofList, Fun.run, Code.eval, LetVal.eval, Env.set, Env.init, Env.read, Env.readArgs,
      Env.bindFields, BinOp.eval, BinOp.evalNat, Val.field, Val.tag, Val.asNat, encPt, encOpt, encList, $ls,*])

/-- One call deep: the body of function `i` with the callees as `callee`. -/
local macro "enter" fuel:ident : tactic =>
  `(tactic| (cases $fuel:ident; (· omega); rename_i $fuel:ident; rw [Prog.run_succ]))

theorem clampAdd_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 13 [some (.nat a), some (.nat b)] = some (.nat (clampAdd a b)) := by
  enter fuel
  eval_src [clampAdd]
  by_cases h : a + b < 1000 <;> simp [h]

theorem isSmall_src (a fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 12 [some (.nat a)] = some (.nat (isSmall a).toNat) := by
  enter fuel
  eval_src [isSmall]
  by_cases h : a < 1000 <;> simp [h]

theorem poly_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 15 [some (.nat a), some (.nat b)] = some (.nat (poly a b)) := by
  enter fuel
  eval_src [poly]

theorem eqn_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 11 [some (.nat a), some (.nat b)] = some (.nat (eqn a b).toNat) := by
  enter fuel
  eval_src [eqn]
  cases hb : a == b <;> simp_all

theorem pick_src (c : Bool) (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 8 [some (.nat c.toNat), some (.nat a), some (.nat b)] =
      some (.nat (pick c a b)) := by
  enter fuel
  cases c <;> eval_src [pick]

theorem band_src (x y : Bool) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 10 [some (.nat x.toNat), some (.nat y.toNat)] =
      some (.nat (band x y).toNat) := by
  enter fuel
  cases x <;> eval_src [band]

theorem fact_src (n fuel : Nat) (h : n < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 14 [some (.nat n)] = some (.nat (fact n)) := by
  induction n generalizing fuel with
  | zero =>
    enter fuel
    eval_src [fact]
  | succ n ih =>
    enter fuel
    have rec := ih fuel (by omega)
    generalize Prog.run ext (Prog.ofList prog) fuel = callee at rec ⊢
    eval_src [fact, rec]

theorem sumTo_src (n acc fuel : Nat) (h : n < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 9 [some (.nat n), some (.nat acc)] = some (.nat (sumTo n acc)) := by
  induction n generalizing fuel acc with
  | zero =>
    enter fuel
    eval_src [sumTo]
  | succ n ih =>
    enter fuel
    have rec := ih (acc + n + 1) fuel (by omega)
    generalize Prog.run ext (Prog.ofList prog) fuel = callee at rec ⊢
    eval_src [sumTo, rec]

/-! Structures, `Option` and `List`. -/

theorem mkPt_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 7 [some (.nat a), some (.nat b)] = some (encPt (mkPt a b)) := by
  enter fuel
  eval_src [mkPt]

theorem swap_src (p : Pt) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 6 [some (encPt p)] = some (encPt (swap p)) := by
  enter fuel
  eval_src [swap]

theorem norm1_src (p : Pt) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 5 [some (encPt p)] = some (.nat (norm1 p)) := by
  enter fuel
  eval_src [norm1]

theorem getOr_src (o : Option Nat) (d fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 3 [some (encOpt o), some (.nat d)] = some (.nat (getOr o d)) := by
  enter fuel
  cases o <;> eval_src [getOr]

theorem firstBig_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 4 [some (.nat a), some (.nat b)] = some (encOpt (firstBig a b)) := by
  enter fuel
  eval_src [firstBig]
  by_cases ha : a < 1000 <;> by_cases hb : b < 1000 <;> simp [ha, hb, encOpt]

theorem sumList_src (l : List Nat) (fuel : Nat) (h : l.length < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 1 [some (encList l)] = some (.nat (sumList l)) := by
  induction l generalizing fuel with
  | nil =>
    enter fuel
    eval_src [sumList]
  | cons x xs ih =>
    enter fuel
    have rec := ih fuel (by simp only [List.length_cons] at h; omega)
    generalize Prog.run ext (Prog.ofList prog) fuel = callee at rec ⊢
    eval_src [sumList, rec]

theorem upTo_src (n fuel : Nat) (h : n < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 2 [some (.nat n)] = some (encList (upTo n)) := by
  induction n generalizing fuel with
  | zero =>
    enter fuel
    eval_src [upTo]
  | succ n ih =>
    enter fuel
    have rec := ih fuel (by omega)
    generalize Prog.run ext (Prog.ofList prog) fuel = callee at rec ⊢
    eval_src [upTo, rec]

theorem upTo_length (n : Nat) : (upTo n).length = n := by
  induction n with
  | zero => rfl
  | succ n ih => simp [upTo, ih]

theorem entry_src (fuel : Nat) (h : 11 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 0 [] = some (.nat entry) := by
  enter fuel
  have h1 := poly_src ext 7 5 fuel (by omega)
  have h2 := fact_src ext 5 fuel (by omega)
  have h3 := clampAdd_src ext (poly 7 5) (fact 5) fuel (by omega)
  have h4 := isSmall_src ext 3 fuel (by omega)
  have h5 := eqn_src ext 4 4 fuel (by omega)
  have h6 := band_src ext (isSmall 3) (eqn 4 4) fuel (by omega)
  have h7 := sumTo_src ext 10 0 fuel (by omega)
  have h8 := pick_src ext (band (isSmall 3) (eqn 4 4)) (sumTo 10 0) 1 fuel (by omega)
  have h9 := mkPt_src ext 3 4 fuel (by omega)
  have h10 := swap_src ext (mkPt 3 4) fuel (by omega)
  have h11 := norm1_src ext (swap (mkPt 3 4)) fuel (by omega)
  have h12 := firstBig_src ext 5 2000 fuel (by omega)
  have h13 := getOr_src ext (firstBig 5 2000) 9 fuel (by omega)
  have h14 := upTo_src ext 6 fuel (by omega)
  have h15 := sumList_src ext (upTo 6) fuel (by rw [upTo_length]; omega)
  generalize Prog.run ext (Prog.ofList prog) fuel = callee at h1 h2 h3 h4 h5 h6 h7 h8 h9 h10 h11 h12 h13 h14 h15 ⊢
  simp [prog, Prog.ofList, Fun.run, Code.eval, LetVal.eval, Env.set, Env.init, Env.read, Env.readArgs,
    BinOp.eval, BinOp.evalNat, entry, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15]

/-! The dump side: the same statements about `compileProg prog`, the module the dump holds, by
`compileProg_ofList_correct`. `ext` is whatever the functions outside the fragment do. -/

local macro "emitted" t:term : tactic =>
  `(tactic| (rw [compileProg_ofList_correct ext prog prog_lowered]; exact $t))

theorem clampAdd_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 13 [some (.nat a), some (.nat b)] = some (.nat (clampAdd a b)) := by
  emitted clampAdd_src ext a b fuel h

theorem isSmall_emitted (a fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 12 [some (.nat a)] = some (.nat (isSmall a).toNat) := by
  emitted isSmall_src ext a fuel h

theorem poly_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 15 [some (.nat a), some (.nat b)] = some (.nat (poly a b)) := by
  emitted poly_src ext a b fuel h

theorem eqn_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 11 [some (.nat a), some (.nat b)] = some (.nat (eqn a b).toNat) := by
  emitted eqn_src ext a b fuel h

theorem pick_emitted (c : Bool) (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 8 [some (.nat c.toNat), some (.nat a), some (.nat b)] =
      some (.nat (pick c a b)) := by
  emitted pick_src ext c a b fuel h

theorem band_emitted (x y : Bool) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 10 [some (.nat x.toNat), some (.nat y.toNat)] =
      some (.nat (band x y).toNat) := by
  emitted band_src ext x y fuel h

/-- Calls nested `n + 1` deep are enough for `fact n`. -/
theorem fact_emitted (n fuel : Nat) (h : n < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 14 [some (.nat n)] = some (.nat (fact n)) := by
  emitted fact_src ext n fuel h

theorem sumTo_emitted (n acc fuel : Nat) (h : n < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 9 [some (.nat n), some (.nat acc)] = some (.nat (sumTo n acc)) := by
  emitted sumTo_src ext n acc fuel h

theorem mkPt_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 7 [some (.nat a), some (.nat b)] = some (encPt (mkPt a b)) := by
  emitted mkPt_src ext a b fuel h

theorem swap_emitted (p : Pt) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 6 [some (encPt p)] = some (encPt (swap p)) := by
  emitted swap_src ext p fuel h

theorem norm1_emitted (p : Pt) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 5 [some (encPt p)] = some (.nat (norm1 p)) := by
  emitted norm1_src ext p fuel h

theorem getOr_emitted (o : Option Nat) (d fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 3 [some (encOpt o), some (.nat d)] = some (.nat (getOr o d)) := by
  emitted getOr_src ext o d fuel h

theorem firstBig_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 4 [some (.nat a), some (.nat b)] = some (encOpt (firstBig a b)) := by
  emitted firstBig_src ext a b fuel h

/-- A list of any length, given calls nested one deeper than it is long. -/
theorem sumList_emitted (l : List Nat) (fuel : Nat) (h : l.length < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 1 [some (encList l)] = some (.nat (sumList l)) := by
  emitted sumList_src ext l fuel h

theorem upTo_emitted (n fuel : Nat) (h : n < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 2 [some (.nat n)] = some (encList (upTo n)) := by
  emitted upTo_src ext n fuel h

/-- The whole program: the entry of the dump returns `entry`. -/
theorem entry_emitted (fuel : Nat) (h : 11 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 0 [] = some (.nat entry) := by
  emitted entry_src ext fuel h

end
end Fx

-- run.sh reads what follows.
#print axioms PathBProved.compileProg_correct
#print axioms Fx.entry_emitted
#print axioms Fx.fact_emitted
#print axioms Fx.sumTo_emitted
#print axioms Fx.clampAdd_emitted
#print axioms Fx.isSmall_emitted
#print axioms Fx.poly_emitted
#print axioms Fx.eqn_emitted
#print axioms Fx.pick_emitted
#print axioms Fx.band_emitted
#print axioms Fx.mkPt_emitted
#print axioms Fx.swap_emitted
#print axioms Fx.norm1_emitted
#print axioms Fx.getOr_emitted
#print axioms Fx.firstBig_emitted
#print axioms Fx.sumList_emitted
#print axioms Fx.upTo_emitted
#eval IO.println s!"entry {Fx.entry}"
#eval Fx.prog.forM fun (i, f) => do
  match compileFun f with
  | some g => IO.println s!"@@ {i}\n{g.text}"
  | none => IO.println s!"@@ {i} not lowered"
