/-
Definitions of the first-order Nat/Bool fragment, and for each one a theorem about the dump the Lean front end
writes for it (docs/notes/lean-pathb.md, "A proved lowering"; run.sh checks the rest of the chain).

`pathb_proved_prog Fx.entry as Fx.prog` exports `Fx.entry` as scripts/lean-pathb-run.sh does and defines `Fx.prog`:
the functions of that dump that the proved lowering wrote, as data. The dump holds the text of
`PathBProved.compileProg Fx.prog` for them, so `*_emitted` below says what the dump computes, under the meaning of
the dump given in lean/PathBProved/IR.lean: the Lean definition, on every argument.

The dump the theorems are about is the one this file's own export makes. run.sh checks that the dump
scripts/lean-pathb-run.sh makes from the definitions is the same text. That is a check and not a given: what Lean's
compiler gives for a definition depends on what it has compiled before in the same process (a second export of
`Fx.entry` in this file inlines `Fx.band`), so nothing after the definitions may come before the export.

The numbers 0 to 8 are the indices of the functions in the dump (`Fx.entry` is the entry, 0; run.sh prints the
others when one moves).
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
/-- Not in the fragment (`≤` is a runtime helper in the dump): the exporter writes it as before. -/
def atMost (a b : Nat) : Bool := a ≤ b

def entry : Nat := clampAdd (poly 7 5) (fact 5) + pick (band (isSmall 3) (eqn 4 4)) (sumTo 10 0) 1

/-- An entry whose callee is outside the fragment (run.sh). -/
def mixed : Nat := if atMost 3 4 then fact 4 else 0

end Fx

-- end of the definitions (run.sh gives scripts/lean-pathb-run.sh the file up to this line)

pathb_proved_prog Fx.entry as Fx.prog

namespace Fx
open PathBProved.Src

/-- Every function of `prog` is lowered by the proved function. -/
theorem prog_lowered : prog.all (fun p => (compileFun p.2).isSome) = true := by decide

/-! The source side: `prog`, which is LCNF as data, evaluates to the Lean definitions. This is what makes
the reading of LCNF (`LeanPathB.Proved.reifyDecl`) and Lean's own compilation to LCNF checked, not trusted, for
these functions. -/

section
variable (ext : Nat → List Nat → Option Nat)

local macro "eval_src" " [" ls:Lean.Parser.Tactic.simpLemma,* "]" : tactic =>
  `(tactic| simp [prog, Prog.ofList, Fun.run, Code.eval, Val.eval, Env.set, Env.init, Env.read, BinOp.eval, $ls,*])

theorem clampAdd_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 6 [a, b] = some (clampAdd a b) := by
  obtain ⟨fuel, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  rw [Prog.run_succ]
  eval_src [clampAdd]
  by_cases h : a + b < 1000 <;> simp [h]

theorem isSmall_src (a fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 5 [a] = some (isSmall a).toNat := by
  obtain ⟨fuel, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  rw [Prog.run_succ]
  eval_src [isSmall]
  by_cases h : a < 1000 <;> simp [h]

theorem poly_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 8 [a, b] = some (poly a b) := by
  obtain ⟨fuel, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  rw [Prog.run_succ]
  eval_src [poly]

theorem eqn_src (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 4 [a, b] = some (eqn a b).toNat := by
  obtain ⟨fuel, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  rw [Prog.run_succ]
  eval_src [eqn]
  cases hb : a == b <;> simp_all

theorem pick_src (c : Bool) (a b fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 1 [c.toNat, a, b] = some (pick c a b) := by
  obtain ⟨fuel, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  rw [Prog.run_succ]
  cases c <;> eval_src [pick]

theorem band_src (x y : Bool) (fuel : Nat) (h : 0 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 3 [x.toNat, y.toNat] = some (band x y).toNat := by
  obtain ⟨fuel, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  rw [Prog.run_succ]
  cases x <;> eval_src [band]

theorem fact_src (n fuel : Nat) (h : n < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 7 [n] = some (fact n) := by
  induction n generalizing fuel with
  | zero =>
    obtain ⟨fuel, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
    rw [Prog.run_succ]
    eval_src [fact]
  | succ n ih =>
    obtain ⟨fuel, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
    have rec := ih fuel (by omega)
    rw [Prog.run_succ]
    generalize Prog.run ext (Prog.ofList prog) fuel = callee at rec ⊢
    eval_src [fact, rec]

theorem sumTo_src (n acc fuel : Nat) (h : n < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 2 [n, acc] = some (sumTo n acc) := by
  induction n generalizing fuel acc with
  | zero =>
    obtain ⟨fuel, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
    rw [Prog.run_succ]
    eval_src [sumTo]
  | succ n ih =>
    obtain ⟨fuel, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
    have rec := ih (acc + n + 1) fuel (by omega)
    rw [Prog.run_succ]
    generalize Prog.run ext (Prog.ofList prog) fuel = callee at rec ⊢
    eval_src [sumTo, rec]

theorem entry_src (fuel : Nat) (h : 11 < fuel) :
    Prog.run ext (Prog.ofList prog) fuel 0 [] = some entry := by
  obtain ⟨fuel, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  have h1 := poly_src ext 7 5 fuel (by omega)
  have h2 := fact_src ext 5 fuel (by omega)
  have h3 := clampAdd_src ext (poly 7 5) (fact 5) fuel (by omega)
  have h4 := isSmall_src ext 3 fuel (by omega)
  have h5 := eqn_src ext 4 4 fuel (by omega)
  have h6 := band_src ext (isSmall 3) (eqn 4 4) fuel (by omega)
  have h7 := sumTo_src ext 10 0 fuel (by omega)
  have h8 := pick_src ext (band (isSmall 3) (eqn 4 4)) (sumTo 10 0) 1 fuel (by omega)
  rw [Prog.run_succ]
  generalize Prog.run ext (Prog.ofList prog) fuel = callee at h1 h2 h3 h4 h5 h6 h7 h8 ⊢
  eval_src [entry, h1, h2, h3, h4, h5, h6, h7, h8]

/-! The dump side: the same statements about `compileProg prog`, the module the dump holds, by
`compileProg_ofList_correct`. `ext` is whatever the functions outside the fragment do; a `Bool` is 0 or 1. -/

theorem clampAdd_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 6 [a, b] = some (clampAdd a b) := by
  rw [compileProg_ofList_correct ext prog prog_lowered]; exact clampAdd_src ext a b fuel h

theorem isSmall_emitted (a fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 5 [a] = some (isSmall a).toNat := by
  rw [compileProg_ofList_correct ext prog prog_lowered]; exact isSmall_src ext a fuel h

theorem poly_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 8 [a, b] = some (poly a b) := by
  rw [compileProg_ofList_correct ext prog prog_lowered]; exact poly_src ext a b fuel h

theorem eqn_emitted (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 4 [a, b] = some (eqn a b).toNat := by
  rw [compileProg_ofList_correct ext prog prog_lowered]; exact eqn_src ext a b fuel h

theorem pick_emitted (c : Bool) (a b fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 1 [c.toNat, a, b] = some (pick c a b) := by
  rw [compileProg_ofList_correct ext prog prog_lowered]; exact pick_src ext c a b fuel h

theorem band_emitted (x y : Bool) (fuel : Nat) (h : 0 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 3 [x.toNat, y.toNat] = some (band x y).toNat := by
  rw [compileProg_ofList_correct ext prog prog_lowered]; exact band_src ext x y fuel h

/-- Calls nested `n + 1` deep are enough for `fact n`. -/
theorem fact_emitted (n fuel : Nat) (h : n < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 7 [n] = some (fact n) := by
  rw [compileProg_ofList_correct ext prog prog_lowered]; exact fact_src ext n fuel h

theorem sumTo_emitted (n acc fuel : Nat) (h : n < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 2 [n, acc] = some (sumTo n acc) := by
  rw [compileProg_ofList_correct ext prog prog_lowered]; exact sumTo_src ext n acc fuel h

/-- The whole program: the entry of the dump returns `entry`. -/
theorem entry_emitted (fuel : Nat) (h : 11 < fuel) :
    IR.Prog.run ext (compileProg prog) fuel 0 [] = some entry := by
  rw [compileProg_ofList_correct ext prog prog_lowered]; exact entry_src ext fuel h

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
#eval IO.println s!"entry {Fx.entry}"
#eval Fx.prog.forM fun (i, f) => do
  match compileFun f with
  | some g => IO.println s!"@@ {i}\n{g.text}"
  | none => IO.println s!"@@ {i} not lowered"
