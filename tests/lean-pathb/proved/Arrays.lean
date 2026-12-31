/-
What the proved lowering took in third (docs/notes/lean-pathb.md, "A proved lowering"): arrays, `Int`, `UInt32`,
the bit operations, `a[i]?` and `a[i]!`; and what `pathb_proved_theorem` proves by itself for them and for
structures, other inductive types, calls of functions that have a theorem, and functions that call themselves.

An array is a value of the model like a string (`Val.arr`, the list of its elements), and the array helpers of the
runtime are functions of values (`PathBProved.Helpers`). `pushLen` is the case that this trusts something for: it
reads `a` after `a.push x`. The runtime may only update `a` in place when nothing else holds it; here something
does, and the theorem says the answer is the one of the Lean definition.

The theorems are stated and proved by the command (`pathb_proved_theorem`); three `example`s hold what it stated.
The lines `#guard_msgs` hold what the command says of a function outside its class.
-/
import LeanPathB
open PathBProved

namespace Ax

def two (a b : Nat) : Array Nat := #[a, b]
def at1 (a : Array Nat) (i : Nat) : Nat := a.getD i 7
def pushLen (a : Array Nat) (x : Nat) : Nat := (a.push x).size + a.size
def toL (a : Array Nat) : List Nat := a.toList
def bang (a : Array Nat) (i : Nat) : Nat := a[i]!
def opt (a : Array Nat) (i : Nat) : Option Nat := a[i]?
def fill (n x : Nat) : Array Nat := Array.replicate n x
def setAt (a : Array Nat) (i x : Nat) : Array Nat := a.set! i x
def sumL : List Nat → Nat
  | [] => 0
  | x :: xs => x + sumL xs
def wide (c : UInt32) : Bool := c ≤ 127
def bits (a b : Nat) : Nat := (a &&& b) + (a >>> 1)

/-! `Int`. -/
def clamp (x : Int) : Int := if x < 0 then 0 else if 255 < x then 255 else x
def dist (a b : Int) : Nat := (a - b).natAbs

/-! A structure, an inductive type without fields, and calls. -/
structure Box where
  lo : Nat
  hi : Nat
inductive Shade where
  | dark | mid | light

@[noinline] def width (b : Box) : Nat := b.hi - b.lo
@[noinline] def grow (b : Box) (n : Nat) : Box := ⟨b.lo, b.hi + n⟩
@[noinline] def shade (n : Nat) : Shade := if n < 10 then .dark else if n < 100 then .mid else .light
@[noinline] def rank (s : Shade) : Nat := match s with
  | .dark => 0
  | .mid => 1
  | .light => 2
/-- Calls of functions that have a theorem. -/
def grown (b : Box) (n : Nat) : Nat := width (grow b n)
def score (b : Box) (o : Option Nat) : Nat := rank (shade (width b)) + (match o with | some v => v | none => 0)

/-! Outside the class of the command. -/
@[noinline] def applyTo (f : Nat → Nat) (x : Nat) : Nat := f x + 1
def viaClosure (x : Nat) : Nat := applyTo (fun y => y + x) x
/-- Outside the fragment of the lowering as well (`Array.any` takes a closure): written by the exporter. -/
@[noinline] def anyBig (a : Array Nat) : Bool := a.any (· > 5)
def usesOwn (a b : Nat) : Nat := if anyBig (two a b) then 1 else 0
/-- Calls a function whose theorem is by induction. -/
def total (a b : Nat) : Nat := sumL (toL (two a b))

def entry : Nat :=
  at1 (two 3 4) 1 + pushLen (two 1 2) 5 + sumL (toL (two 5 6)) + bang (two 8 9) 0 +
    (match opt (two 1 2) 5 with | some v => v | none => 100) + at1 (fill 3 2) 2 + at1 (setAt (two 1 2) 0 50) 0 +
    (if wide 65 then 1000 else 0) + bits 6 3 + (clamp 300).toNat + dist 3 10 + grown ⟨2, 9⟩ 4 +
    score ⟨0, 50⟩ (some 7) + viaClosure 4 + usesOwn 1 9 + total 20 30

end Ax

-- end of the definitions (run.sh gives scripts/lean-pathb-run.sh the file up to this line)

pathb_proved_prog Ax.entry as Ax.prog

namespace Ax
open PathBProved.Src

theorem prog_lowered : prog.all (fun p => (compileFun p.2).isSome) = true := by decide

/-- The indices used below. When the export orders the functions differently, this fails first. -/
example : (prog.filter (fun p => p.1 == 6 || p.1 == 12 || p.1 == 15 || p.1 == 17)).map (fun p => (p.1, p.2.name)) =
    [(6, "Ax.at1"), (12, "Ax.pushLen"), (15, "Ax.sumL"), (17, "Ax.score")] := by decide

end Ax

/-! By the command. -/
pathb_proved_theorem Ax.two in Ax.prog as Ax.two_emitted
pathb_proved_theorem Ax.at1 in Ax.prog as Ax.at1_emitted
pathb_proved_theorem Ax.pushLen in Ax.prog as Ax.pushLen_emitted
pathb_proved_theorem Ax.toL in Ax.prog as Ax.toL_emitted
pathb_proved_theorem Ax.bang in Ax.prog as Ax.bang_emitted
pathb_proved_theorem Ax.opt in Ax.prog as Ax.opt_emitted
pathb_proved_theorem Ax.fill in Ax.prog as Ax.fill_emitted
pathb_proved_theorem Ax.setAt in Ax.prog as Ax.setAt_emitted
pathb_proved_theorem Ax.sumL in Ax.prog as Ax.sumL_emitted
pathb_proved_theorem Ax.bits in Ax.prog as Ax.bits_emitted
pathb_proved_theorem Ax.clamp in Ax.prog as Ax.clamp_emitted
pathb_proved_theorem Ax.dist in Ax.prog as Ax.dist_emitted
pathb_proved_theorem Ax.width in Ax.prog as Ax.width_emitted
pathb_proved_theorem Ax.grow in Ax.prog as Ax.grow_emitted
pathb_proved_theorem Ax.shade in Ax.prog as Ax.shade_emitted
pathb_proved_theorem Ax.rank in Ax.prog as Ax.rank_emitted
pathb_proved_theorem Ax.grown in Ax.prog as Ax.grown_emitted
pathb_proved_theorem Ax.score in Ax.prog as Ax.score_emitted

/-! What the statements are. -/
example : ∀ (ext : Nat → List (Option Val) → Option Val) (prim : Prim) (_ : Helpers prim) (x1 : Array Nat) (x2 : Nat)
    (fuel : Nat) (_ : 0 < fuel),
    IR.Prog.run ext prim (compileProg Ax.prog) fuel 6
      [some (Enc.enc x1), some (.nat x2)] = some (.nat (Ax.at1 x1 x2)) := @Ax.at1_emitted
example : ∀ (ext : Nat → List (Option Val) → Option Val) (prim : Prim) (_ : Helpers prim) (x1 : Array Nat) (x2 : Nat)
    (fuel : Nat) (_ : 0 < fuel),
    IR.Prog.run ext prim (compileProg Ax.prog) fuel 12
      [some (Enc.enc x1), some (.nat x2)] = some (.nat (Ax.pushLen x1 x2)) := @Ax.pushLen_emitted
example : ∀ (ext : Nat → List (Option Val) → Option Val) (prim : Prim) (x1 : Ax.Box) (x2 : Option Nat)
    (fuel : Nat) (_ : 1 < fuel),
    IR.Prog.run ext prim (compileProg Ax.prog) fuel 17
      [some (Enc.enc x1), some (Enc.enc x2)] = some (.nat (Ax.score x1 x2)) := @Ax.score_emitted
example : ∀ (ext : Nat → List (Option Val) → Option Val) (prim : Prim) (x1 : List Nat)
    (fuel : Nat) (_ : x1.length < fuel),
    IR.Prog.run ext prim (compileProg Ax.prog) fuel 15
      [some (Enc.enc x1)] = some (.nat (Ax.sumL x1)) := @Ax.sumL_emitted
example (b : Ax.Box) : Enc.enc b = .ctor 0 [.nat b.lo, .nat b.hi] := by cases b; rfl
example : Enc.enc Ax.Shade.light = .nat 2 := rfl

/-! Outside the class: the command refuses each by name and says why. -/

/-- error: pathb_proved_theorem: Ax.applyTo is outside the class this command proves (the type Nat → Nat has no encoding as a value of the dump (it is not a data type)) -/
#guard_msgs in
pathb_proved_theorem Ax.applyTo in Ax.prog as Ax.applyTo_emitted

/-- error: pathb_proved_theorem: Ax.viaClosure is outside the class this command proves (it calls Ax.applyTo, which has no theorem) -/
#guard_msgs in
pathb_proved_theorem Ax.viaClosure in Ax.prog as Ax.viaClosure_emitted

/-- error: pathb_proved_theorem: Ax.anyBig is not a function of Ax.prog (it was not written by the proved lowering, or it was inlined) -/
#guard_msgs in
pathb_proved_theorem Ax.anyBig in Ax.prog as Ax.anyBig_emitted

/-- error: pathb_proved_theorem: Ax.total is outside the class this command proves (it calls Ax.sumL, whose theorem is by induction) -/
#guard_msgs in
pathb_proved_theorem Ax.total in Ax.prog as Ax.total_emitted

/-- error: pathb_proved_theorem: Ax.wide is outside the class this command proves (the type UInt32 has no encoding as a value of the dump (no instance of PathBProved.Enc)) -/
#guard_msgs in
pathb_proved_theorem Ax.wide in Ax.prog as Ax.wide_emitted

-- run.sh reads what follows.
#print axioms Ax.two_emitted
#print axioms Ax.at1_emitted
#print axioms Ax.pushLen_emitted
#print axioms Ax.toL_emitted
#print axioms Ax.bang_emitted
#print axioms Ax.opt_emitted
#print axioms Ax.fill_emitted
#print axioms Ax.setAt_emitted
#print axioms Ax.sumL_emitted
#print axioms Ax.bits_emitted
#print axioms Ax.clamp_emitted
#print axioms Ax.dist_emitted
#print axioms Ax.width_emitted
#print axioms Ax.grow_emitted
#print axioms Ax.shade_emitted
#print axioms Ax.rank_emitted
#print axioms Ax.grown_emitted
#print axioms Ax.score_emitted
#eval IO.println s!"entry {Ax.entry}"
#eval Ax.prog.forM fun (i, f) => do
  match compileFun f with
  | some g => IO.println s!"@@ {i}\n{g.text}"
  | none => IO.println s!"@@ {i} not lowered"
