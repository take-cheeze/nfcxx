import PathBProved.IR

/-!
The source of the proved lowering: Lean's compiled code (LCNF, after `Lean.Compiler.LCNF.compile`) for the
first-order `Nat`/`Bool` fragment, as data, and what it means.

It is LCNF and not Lean terms because that is what the exporter lowers: a function body is a tree of `let`s that ends
in a `return` or a `cases`. `LeanPathB/Proved.lean` reads a `Lean.Compiler.LCNF.Decl` into this form (and refuses
whatever does not fit).

A value is a natural number, or nothing (a closure, which this fragment only ever binds and passes by). A `Bool` is
0 or 1, and so is a `Decidable`. A variable is a number; a function's parameters are 0, 1, ...
-/

namespace PathBProved
namespace Src

/-- The value of a `let`. -/
inductive Val where
  /-- A `Nat` literal (and `Nat.zero`). -/
  | lit (n : Nat)
  /-- `Bool.true` or `Bool.false`. -/
  | boolLit (b : Bool)
  /-- Another variable: `instOfNatNat x`, `Decidable.decide _ x`, a bare variable. -/
  | alias (x : Nat)
  /-- `instHAdd _ instAddNat a b` and the like, `Nat.add a b` and the like, `Nat.decLt a b`,
  `instBEqOfDecidableEq _ instDecidableEqNat a b`, `instDecidableEqBool a b`. -/
  | bin (op : BinOp) (a b : Nat)
  /-- `Nat.succ a`. -/
  | succ (a : Nat)
  /-- A function of the module on all its arguments. -/
  | call (f : Nat) (args : List Nat)
  /-- An instance kept as a value (`instDecidableEqNat` with no arguments): a closure of function `f`. The fragment
  never reads it. -/
  | closure (f arity : Nat)
  deriving Repr, Inhabited

/-- A function body. -/
inductive Code where
  | let_ (x : Nat) (v : Val) (k : Code)
  /-- `cases x` with the arms `Bool.false` and `Bool.true`. -/
  | casesBool (x : Nat) (f t : Code)
  /-- `cases x` with the arms `Nat.zero` and `Nat.succ p`. -/
  | casesNat (x : Nat) (z : Code) (p : Nat) (s : Code)
  | ret (x : Nat)
  deriving Repr, Inhabited

structure Fun where
  name : String
  nparams : Nat
  body : Code
  deriving Repr, Inhabited

/-- The variables in scope. -/
abbrev Env := Nat → Option Nat

def Env.set (e : Env) (x : Nat) (v : Option Nat) : Env := fun i => if i = x then v else e i

def Env.read (e : Env) : List Nat → Option (List Nat)
  | [] => some []
  | a :: l => match e a, Env.read e l with
    | some v, some vs => some (v :: vs)
    | _, _ => none

def Env.init (args : List Nat) : Env := fun i => args[i]?

/-- The value bound by a `let`: `none` when it cannot be computed, `some none` for a closure. -/
def Val.eval (ext : Nat → List Nat → Option Nat) (e : Env) : Val → Option (Option Nat)
  | .lit n => some (some n)
  | .boolLit b => some (some b.toNat)
  | .alias x => some (e x)
  | .bin op a b =>
    match e a, e b with
    | some x, some y => some (some (op.eval x y))
    | _, _ => none
  | .succ a =>
    match e a with
    | some x => some (some (x + 1))
    | none => none
  | .call f args =>
    match e.read args with
    | some vs =>
      match ext f vs with
      | some v => some (some v)
      | none => none
    | none => none
  | .closure _ _ => some none

def Code.eval (ext : Nat → List Nat → Option Nat) : Code → Env → Option Nat
  | .let_ x v k, e =>
    match v.eval ext e with
    | some r => k.eval ext (e.set x r)
    | none => none
  | .casesBool x f t, e =>
    match e x with
    | some 0 => f.eval ext e
    | some 1 => t.eval ext e
    | _ => none
  | .casesNat x z p s, e =>
    match e x with
    | some 0 => z.eval ext e
    | some (n + 1) => s.eval ext (e.set p (some n))
    | none => none
  | .ret x, e => e x

def Fun.run (ext : Nat → List Nat → Option Nat) (f : Fun) (args : List Nat) : Option Nat :=
  if args.length = f.nparams then f.body.eval ext (Env.init args) else none

abbrev Prog := Nat → Option Fun

/-- Function `i` on `args`, with calls nested at most `fuel` deep; a function that is not in `p` is `ext`. -/
def Prog.run (ext : Nat → List Nat → Option Nat) (p : Prog) : Nat → Nat → List Nat → Option Nat
  | 0, _, _ => none
  | fuel + 1, i, args =>
    match p i with
    | some f => f.run (Prog.run ext p fuel) args
    | none => ext i args

theorem Prog.run_succ (ext : Nat → List Nat → Option Nat) (p : Prog) (fuel i : Nat) (args : List Nat) :
    Prog.run ext p (fuel + 1) i args =
      match p i with
      | some f => f.run (Prog.run ext p fuel) args
      | none => ext i args := rfl

end Src
end PathBProved
