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

The numbers 0 to 19 are the indices of the functions in the dump (`Fx.entry` is the entry, 0); an `example` below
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

/-- Two `if`s one after the other: the second is a join point of the first. -/
def twoIfs (a b : Nat) : Nat := (if a < 5 then 1 else 2) + (if b < 5 then 10 else 20)

/-- `≤` on numbers and `++` and `=` on strings are helpers of the runtime (`extern` in the dump). -/
def atMost (a b : Nat) : Bool := a ≤ b
def greet (s : String) : String := "hi " ++ s

/-- Not in the fragment (`Array.any` takes a closure, and the helper calls it): the exporter writes it as before. -/
def twoLen (a b : Nat) : Nat := if #[a, b].any (· > 5) then 0 else 2 + a

def entry : Nat :=
  clampAdd (poly 7 5) (fact 5) + pick (band (isSmall 3) (eqn 4 4)) (sumTo 10 0) 1 +
    norm1 (swap (mkPt 3 4)) + getOr (firstBig 5 2000) 9 + sumList (upTo 6) +
    pick (atMost 3 4) 1 0 + pick (decide (greet "a" = "hi a")) 1 0 + twoIfs 3 7

/-- An entry whose callee is outside the fragment (run.sh). -/
def mixed : Nat := if atMost 3 4 then fact (twoLen 1 1 + 1) else 0

end Fx

-- end of the definitions (run.sh gives scripts/lean-pathb-run.sh the file up to this line)

pathb_proved_prog Fx.entry as Fx.prog

namespace Fx
open PathBProved.Src

/-- Every function of `prog` is lowered by the proved function. -/
theorem prog_lowered : prog.all (fun p => (compileFun p.2).isSome) = true := by decide

/-- The indices used below. When the export orders the functions differently, this fails first. -/
example : prog.map (fun p => (p.1, p.2.name)) =
    [(0, "Fx.entry"), (1, "Fx.twoIfs"), (2, "Fx.pick"), (38, "instDecidableEqString"), (4, "Fx.greet"),
     (5, "Fx.atMost"), (6, "Fx.sumList"), (7, "Fx.upTo"), (8, "Fx.getOr"), (9, "Fx.firstBig"), (10, "Fx.norm1"),
     (11, "Fx.swap"), (12, "Fx.mkPt"), (13, "Fx.sumTo"), (14, "Fx.band"), (15, "Fx.eqn"), (16, "Fx.isSmall"),
     (17, "Fx.clampAdd"), (18, "Fx.fact"), (19, "Fx.poly")] := by decide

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
variable (ext : Nat → List (Option Val) → Option Val) (prim : Prim)

/-- What the helpers of the runtime used here compute. These are hypotheses of the theorems that need them: the
runtime (tests/lean-pathb/runtime/leanrt.c) is trusted to meet them. -/
structure Helpers (prim : Prim) : Prop where
  natLe : ∀ a b, prim "leanrt_nat_decle" [.nat a, .nat b] = some (.nat (if a ≤ b then 1 else 0))
  strAppend : ∀ a b, prim "leanrt_string_append" [.str a, .str b] = some (.str (a ++ b))
  strEq : ∀ a b, prim "leanrt_string_eq" [.str a, .str b] = some (.nat (decide (a = b)).toNat)

local macro "eval_src" " [" ls:Lean.Parser.Tactic.simpLemma,* "]" : tactic =>
  `(tactic| simp [prog, Prog.ofList, Fun.run, Code.eval, LetVal.eval, Env.set, Env.init, Env.read, Env.readArgs,
      Env.bindFields, Env.bindAll, Jps.set, BinOp.eval, BinOp.evalNat, Val.field, Val.tag, Val.asNat, encPt, encOpt, encList, $ls,*])

/-- One call deep: the body of function `i` with the callees as `callee`. -/
local macro "enter" fuel:ident : tactic =>
  `(tactic| (cases $fuel:ident; (· omega); rename_i $fuel:ident; rw [Prog.run_succ]))

theorem clampAdd_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 17 [some (.nat a), some (.nat b)] = some (.nat (clampAdd a b)) := by
  enter fuel
  eval_src [clampAdd]
  by_cases h : a + b < 1000 <;> simp [h]

theorem isSmall_src (a fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 16 [some (.nat a)] = some (.nat (isSmall a).toNat) := by
  enter fuel
  eval_src [isSmall]
  by_cases h : a < 1000 <;> simp [h]

theorem poly_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 19 [some (.nat a), some (.nat b)] = some (.nat (poly a b)) := by
  enter fuel
  eval_src [poly]

theorem eqn_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 15 [some (.nat a), some (.nat b)] = some (.nat (eqn a b).toNat) := by
  enter fuel
  eval_src [eqn]
  cases hb : a == b <;> simp_all

theorem pick_src (c : Bool) (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 2 [some (.nat c.toNat), some (.nat a), some (.nat b)] =
      some (.nat (pick c a b)) := by
  enter fuel
  cases c <;> eval_src [pick]

theorem band_src (x y : Bool) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 14 [some (.nat x.toNat), some (.nat y.toNat)] =
      some (.nat (band x y).toNat) := by
  enter fuel
  cases x <;> eval_src [band]

theorem fact_src (n fuel : Nat) (h : n < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 18 [some (.nat n)] = some (.nat (fact n)) := by
  induction n generalizing fuel with
  | zero =>
    enter fuel
    eval_src [fact]
  | succ n ih =>
    enter fuel
    have rec := ih fuel (by omega)
    generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at rec ⊢
    eval_src [fact, rec]

theorem sumTo_src (n acc fuel : Nat) (h : n < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 13 [some (.nat n), some (.nat acc)] = some (.nat (sumTo n acc)) := by
  induction n generalizing fuel acc with
  | zero =>
    enter fuel
    eval_src [sumTo]
  | succ n ih =>
    enter fuel
    have rec := ih (acc + n + 1) fuel (by omega)
    generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at rec ⊢
    eval_src [sumTo, rec]

/-! Structures, `Option` and `List`. -/

theorem mkPt_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 12 [some (.nat a), some (.nat b)] = some (encPt (mkPt a b)) := by
  enter fuel
  eval_src [mkPt]

theorem swap_src (p : Pt) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 11 [some (encPt p)] = some (encPt (swap p)) := by
  enter fuel
  eval_src [swap]

theorem norm1_src (p : Pt) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 10 [some (encPt p)] = some (.nat (norm1 p)) := by
  enter fuel
  eval_src [norm1]

theorem getOr_src (o : Option Nat) (d fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 8 [some (encOpt o), some (.nat d)] = some (.nat (getOr o d)) := by
  enter fuel
  cases o <;> eval_src [getOr]

theorem firstBig_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 9 [some (.nat a), some (.nat b)] = some (encOpt (firstBig a b)) := by
  enter fuel
  eval_src [firstBig]
  by_cases ha : a < 1000 <;> by_cases hb : b < 1000 <;> simp [ha, hb, encOpt]

theorem sumList_src (l : List Nat) (fuel : Nat) (h : l.length < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 6 [some (encList l)] = some (.nat (sumList l)) := by
  induction l generalizing fuel with
  | nil =>
    enter fuel
    eval_src [sumList]
  | cons x xs ih =>
    enter fuel
    have rec := ih fuel (by simp only [List.length_cons] at h; omega)
    generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at rec ⊢
    eval_src [sumList, rec]

theorem upTo_src (n fuel : Nat) (h : n < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 7 [some (.nat n)] = some (encList (upTo n)) := by
  induction n generalizing fuel with
  | zero =>
    enter fuel
    eval_src [upTo]
  | succ n ih =>
    enter fuel
    have rec := ih fuel (by omega)
    generalize Prog.run ext prim (Prog.ofList prog) fuel = callee at rec ⊢
    eval_src [upTo, rec]

/-! A join point. -/

theorem twoIfs_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 1 [some (.nat a), some (.nat b)] = some (.nat (twoIfs a b)) := by
  enter fuel
  eval_src [twoIfs]
  by_cases ha : a < 5 <;> by_cases hb : b < 5 <;> simp [ha, hb]

/-! Helpers of the runtime. -/

theorem atMost_src (hp : Helpers prim) (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 5 [some (.nat a), some (.nat b)] = some (.nat (atMost a b).toNat) := by
  enter fuel
  eval_src [atMost, hp.natLe]
  by_cases h : a ≤ b <;> simp [h]

theorem greet_src (hp : Helpers prim) (s : String) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 4 [some (.str s)] = some (.str (greet s)) := by
  enter fuel
  eval_src [greet, hp.strAppend]

/-- The wrapper the exporter adds for `=` on strings (function 38 of the dump). -/
theorem strEq_src (hp : Helpers prim) (a b : String) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 38 [some (.str a), some (.str b)] =
      some (.nat (decide (a = b)).toNat) := by
  cases fuel
  · omega
  · rw [Prog.run_succ]
    eval_src [hp.strEq]

theorem upTo_length (n : Nat) : (upTo n).length = n := by
  induction n with
  | zero => rfl
  | succ n ih => simp [upTo, ih]

theorem entry_src (hp : Helpers prim) (fuel : Nat) (h : 11 < fuel) :
    Prog.run ext prim (Prog.ofList prog) fuel 0 [] = some (.nat entry) := by
  enter fuel
  have h1 := poly_src ext prim 7 5 fuel (by omega)
  have h2 := fact_src ext prim 5 fuel (by omega)
  have h3 := clampAdd_src ext prim (poly 7 5) (fact 5) fuel (by omega)
  have h4 := isSmall_src ext prim 3 fuel (by omega)
  have h5 := eqn_src ext prim 4 4 fuel (by omega)
  have h6 := band_src ext prim (isSmall 3) (eqn 4 4) fuel (by omega)
  have h7 := sumTo_src ext prim 10 0 fuel (by omega)
  have h8 := pick_src ext prim (band (isSmall 3) (eqn 4 4)) (sumTo 10 0) 1 fuel (by omega)
  have h9 := mkPt_src ext prim 3 4 fuel (by omega)
  have h10 := swap_src ext prim (mkPt 3 4) fuel (by omega)
  have h11 := norm1_src ext prim (swap (mkPt 3 4)) fuel (by omega)
  have h12 := firstBig_src ext prim 5 2000 fuel (by omega)
  have h13 := getOr_src ext prim (firstBig 5 2000) 9 fuel (by omega)
  have h14 := upTo_src ext prim 6 fuel (by omega)
  have h15 := sumList_src ext prim (upTo 6) fuel (by rw [upTo_length]; omega)
  have h16 := atMost_src ext prim hp 3 4 fuel (by omega)
  have h17 := greet_src ext prim hp "a" fuel (by omega)
  have h20 := strEq_src ext prim hp (greet "a") "hi a" fuel (by omega)
  have h21 := twoIfs_src ext prim 3 7 fuel (by omega)
  have h18 := pick_src ext prim (atMost 3 4) 1 0 fuel (by omega)
  have h19 := pick_src ext prim (decide (greet "a" = "hi a")) 1 0 fuel (by omega)
  generalize Prog.run ext prim (Prog.ofList prog) fuel = callee
    at h1 h2 h3 h4 h5 h6 h7 h8 h9 h10 h11 h12 h13 h14 h15 h16 h17 h18 h19 h20 h21 ⊢
  simp [prog, Prog.ofList, Fun.run, Code.eval, LetVal.eval, Env.set, Env.init, Env.read, Env.readArgs,
    BinOp.eval, BinOp.evalNat, entry, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, h16, h17, h18, h19, h20, h21]

/-! The dump side: the same statements about `compileProg prog`, the module the dump holds, by
`compileProg_ofList_correct`. `ext` is whatever the functions outside the fragment do. -/

local macro "emitted" t:term : tactic =>
  `(tactic| (rw [compileProg_ofList_correct ext prim prog prog_lowered]; exact $t))

theorem clampAdd_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 17 [some (.nat a), some (.nat b)] = some (.nat (clampAdd a b)) := by
  emitted clampAdd_src ext prim a b fuel h

theorem isSmall_emitted (a fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 16 [some (.nat a)] = some (.nat (isSmall a).toNat) := by
  emitted isSmall_src ext prim a fuel h

theorem poly_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 19 [some (.nat a), some (.nat b)] = some (.nat (poly a b)) := by
  emitted poly_src ext prim a b fuel h

theorem eqn_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 15 [some (.nat a), some (.nat b)] = some (.nat (eqn a b).toNat) := by
  emitted eqn_src ext prim a b fuel h

theorem pick_emitted (c : Bool) (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 2 [some (.nat c.toNat), some (.nat a), some (.nat b)] =
      some (.nat (pick c a b)) := by
  emitted pick_src ext prim c a b fuel h

theorem band_emitted (x y : Bool) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 14 [some (.nat x.toNat), some (.nat y.toNat)] =
      some (.nat (band x y).toNat) := by
  emitted band_src ext prim x y fuel h

/-- Calls nested `n + 1` deep are enough for `fact n`. -/
theorem fact_emitted (n fuel : Nat) (h : n < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 18 [some (.nat n)] = some (.nat (fact n)) := by
  emitted fact_src ext prim n fuel h

theorem sumTo_emitted (n acc fuel : Nat) (h : n < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 13 [some (.nat n), some (.nat acc)] = some (.nat (sumTo n acc)) := by
  emitted sumTo_src ext prim n acc fuel h

theorem mkPt_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 12 [some (.nat a), some (.nat b)] = some (encPt (mkPt a b)) := by
  emitted mkPt_src ext prim a b fuel h

theorem swap_emitted (p : Pt) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 11 [some (encPt p)] = some (encPt (swap p)) := by
  emitted swap_src ext prim p fuel h

theorem norm1_emitted (p : Pt) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 10 [some (encPt p)] = some (.nat (norm1 p)) := by
  emitted norm1_src ext prim p fuel h

theorem getOr_emitted (o : Option Nat) (d fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 8 [some (encOpt o), some (.nat d)] = some (.nat (getOr o d)) := by
  emitted getOr_src ext prim o d fuel h

theorem firstBig_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 9 [some (.nat a), some (.nat b)] = some (encOpt (firstBig a b)) := by
  emitted firstBig_src ext prim a b fuel h

/-- A list of any length, given calls nested one deeper than it is long. -/
theorem sumList_emitted (l : List Nat) (fuel : Nat) (h : l.length < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 6 [some (encList l)] = some (.nat (sumList l)) := by
  emitted sumList_src ext prim l fuel h

theorem upTo_emitted (n fuel : Nat) (h : n < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 7 [some (.nat n)] = some (encList (upTo n)) := by
  emitted upTo_src ext prim n fuel h

theorem twoIfs_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 1 [some (.nat a), some (.nat b)] = some (.nat (twoIfs a b)) := by
  emitted twoIfs_src ext prim a b fuel h

theorem atMost_emitted (hp : Helpers prim) (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 5 [some (.nat a), some (.nat b)] =
      some (.nat (atMost a b).toNat) := by
  emitted atMost_src ext prim hp a b fuel h

theorem greet_emitted (hp : Helpers prim) (s : String) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 4 [some (.str s)] = some (.str (greet s)) := by
  emitted greet_src ext prim hp s fuel h

/-- The whole program: the entry of the dump returns `entry`. -/
theorem entry_emitted (hp : Helpers prim) (fuel : Nat) (h : 11 < fuel) :
    IR.Prog.run ext prim (compileProg prog) fuel 0 [] = some (.nat entry) := by
  emitted entry_src ext prim hp fuel h

end
end Fx

/-! The same statements for the simplest functions (numbers and booleans in and out, no call), stated and proved
by the command (`pathb_proved_theorem`, lean/LeanPathB/ProvedCmd.lean). -/
pathb_proved_theorem Fx.twoIfs in Fx.prog as Fx.twoIfs_auto
pathb_proved_theorem Fx.pick in Fx.prog as Fx.pick_auto
pathb_proved_theorem Fx.band in Fx.prog as Fx.band_auto
pathb_proved_theorem Fx.eqn in Fx.prog as Fx.eqn_auto
pathb_proved_theorem Fx.isSmall in Fx.prog as Fx.isSmall_auto
pathb_proved_theorem Fx.clampAdd in Fx.prog as Fx.clampAdd_auto
pathb_proved_theorem Fx.poly in Fx.prog as Fx.poly_auto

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
#print axioms Fx.atMost_emitted
#print axioms Fx.greet_emitted
#print axioms Fx.twoIfs_emitted
#print axioms Fx.twoIfs_auto
#print axioms Fx.pick_auto
#print axioms Fx.band_auto
#print axioms Fx.eqn_auto
#print axioms Fx.isSmall_auto
#print axioms Fx.clampAdd_auto
#print axioms Fx.poly_auto
#eval IO.println s!"entry {Fx.entry}"
#eval Fx.prog.forM fun (i, f) => do
  match compileFun f with
  | some g => IO.println s!"@@ {i}\n{g.text}"
  | none => IO.println s!"@@ {i} not lowered"
